/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_uarttest.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* Raw, single-consumer USART measurement harness (batch B, H-06).
 *
 * Why a separate image: /dev/console and /dev/ttyS0 share one uart_dev_s, so
 * two tasks calling read() on them steal characters from each other and the
 * resulting "loss" would be an artefact of the test, not of the driver.  This
 * image builds without NSH, so the init task is the only reader.
 *
 * What one run reports, per layer:
 *   - frames the host sent that never arrived / arrived corrupt (seq, CRC)
 *   - characters the driver pulled out of RDR (rdr) versus characters this
 *     task read (app); the difference is what the ring or the consumer lost
 *   - hardware overruns (ore) and line errors (fe/ne/pe), separately
 *   - TX: frames this task generates, verified by the host, plus the number
 *     of characters handed to the transmitter
 *   - timing (diagnostic image only): longest ISR run, longest window with
 *     RX interrupts off, longest gap between ISR entries
 *
 * Modes exist so the same payload can be run through different consumers:
 *   raw    - read and validate as fast as possible (no output at all)
 *   echo   - write every received payload byte back immediately, one write()
 *            per byte; same pace as NSH's readline echo, shows what
 *            per-character output costs the receive path
 *   stall  - sleep `ms` every 32 payload bytes: deliberate back-pressure, used
 *            to force ring overflow on purpose (recovery test)
 *
 * Everything is driven by framed commands, so no shell is needed.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <nuttx/arch.h>
#include <nuttx/clock.h>

#include <termios.h>

#include "include/sf32_serial.h"

#ifdef CONFIG_SF32_UART_TEST

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define UT_MAGIC0       0x53        /* 'S' */
#define UT_MAGIC1       0x46        /* 'F' */
#define UT_TYPE_DATA    0x01
#define UT_TYPE_CTRL    0x02

/* Overhead of one frame: magic(2) type(1) seq(4) len(2) crc(4) */

#define UT_FRAME_OVER   13
#define UT_PAYLOAD_MAX  512
#define UT_CTRL_MAX     64
#define UT_REPLY_MAX    256
#define UT_TX_MAX       256

/* A run ends when the announced payload arrived, or when the line has been
 * quiet for this long.  The quiet path is what lets a *lossy* run finish: if
 * bytes are missing, the expected count is never reached.
 */

#define UT_QUIET_MS     600
#define UT_DRAIN_MS     150
#define UT_POLL_MS      1
#define UT_STALL_EVERY  32

/* A run must end even when nothing usable arrives (review B1): the byte cap
 * only covered "lots of damaged data", not "no valid frame at all".  The
 * deadline is absolute from the moment the run is accepted.
 */

#define UT_RUN_MAX_MS   120000

/* Writes go to a non-blocking console: short writes and EAGAIN are normal and
 * must not silently truncate a report (review B2).  Retry within this budget,
 * and account for anything that never went out.
 */

#define UT_WRITE_TIMEOUT_MS 2000

/* Bound for the drain phase, so a stuck line cannot hold the report forever. */

#define UT_DRAIN_MAX_MS 500

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum ut_state_e
{
  UT_ST_MAGIC0 = 0,
  UT_ST_MAGIC1,
  UT_ST_TYPE,
  UT_ST_SEQ,
  UT_ST_LEN,
  UT_ST_PAYLOAD,
  UT_ST_CRC,
};

struct ut_parser_s
{
  enum ut_state_e state;
  uint8_t  type;
  uint32_t seq;
  uint32_t crc;                 /* running CRC over type..payload */
  uint16_t len;
  uint16_t got;
  uint32_t crcword;             /* trailing CRC, LSB first */
  uint8_t  crcgot;
};

struct ut_run_s
{
  char     mode[8];
  int      stall_ms;
  uint32_t expected;            /* payload bytes the host announced */
  uint32_t payload;             /* payload bytes actually received */
  uint32_t frames;
  uint32_t lost;                /* sequence gaps */
  uint32_t dup;                 /* repeated or out-of-order sequences */
  uint32_t crcerr;
  uint32_t resync;              /* bytes discarded while hunting for magic */
  uint32_t app_bytes;           /* every byte read() returned */
  bool     have_seq;
  uint32_t next_seq;
  bool     active;
  bool     running;
  uint32_t paynow;              /* payload bytes seen in this run so far */
  uint32_t tx_written;          /* bytes accepted by write() this run      */
  uint32_t tx_lost;             /* bytes the port never took (B2)          */
  uint32_t tx_failures;         /* write attempts that gave up             */
  uint32_t rd_calls;            /* read() calls that returned data or EAGAIN */
  uint32_t rd_max;              /* largest single read() return            */
  uint32_t rd_eagain;           /* read() calls that returned EAGAIN       */
  const char *reason;           /* why the run ended                       */
  int64_t  start_ms;
  int64_t  last_ms;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct ut_parser_s g_parser;
static struct ut_run_s    g_run;
static int                g_fd = -1;
static struct termios     g_console_tio;   /* flags as the console had them */

static uint8_t  g_ctrlbuf[UT_CTRL_MAX + 1];
static uint16_t g_ctrllen;

/* Receive scratch.  The parser is a byte state machine, so this buffer never
 * has to hold a whole frame.
 */

static uint8_t g_rxchunk[256];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Software CRC-32 (IEEE 802.3), bitwise: about 2 us per byte here, which is
 * well under the 10 us byte time at 1 Mbaud, so the check cannot itself
 * become the bottleneck.  Avoids adding a table or a library to the path.
 */

static uint32_t ut_crc_byte(uint32_t crc, uint8_t byte)
{
  int i;

  crc ^= byte;
  for (i = 0; i < 8; i++)
    {
      crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
    }

  return crc;
}

static uint32_t ut_crc(uint32_t crc, const uint8_t *data, size_t len)
{
  size_t i;

  for (i = 0; i < len; i++)
    {
      crc = ut_crc_byte(crc, data[i]);
    }

  return crc;
}

static int64_t ut_now_ms(void)
{
  /* CONFIG_USEC_PER_TICK is 1000 on this board, so one tick is one ms.  Used
   * only for durations and quiet-time detection; the host times the same run
   * with its own clock, so a 1 ms granularity is both honest and sufficient.
   */

  return (int64_t)clock_systime_ticks() * (1000 / USEC_PER_TICK);
}

static void ut_write_all(const void *data, size_t len)
{
  const uint8_t *p = (const uint8_t *)data;
  ssize_t n;
  int64_t deadline = ut_now_ms() + UT_WRITE_TIMEOUT_MS;

  while (len > 0)
    {
      n = write(g_fd, p, len);
      if (n > 0)
        {
          p   += n;
          len -= (size_t)n;
          g_run.tx_written += (uint32_t)n;
          continue;
        }

      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0 && errno != EAGAIN)
        {
          break;
        }

      /* EAGAIN or a short write: the transmitter buffer is full.  Retry, but
       * only until the deadline - a permanently stuck port must end as a
       * failure instead of hanging or silently dropping the tail (B2).
       */

      if (ut_now_ms() > deadline)
        {
          break;
        }

      usleep(500);
    }

  if (len > 0)
    {
      g_run.tx_lost += (uint32_t)len;
      g_run.tx_failures++;
    }
}

static void ut_reply(const char *fmt, ...)
{
  char buf[UT_REPLY_MAX];
  va_list ap;
  int len;

  va_start(ap, fmt);
  len = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
  va_end(ap);

  if (len < 0)
    {
      return;
    }

  if (len > (int)sizeof(buf) - 2)
    {
      len = sizeof(buf) - 2;
    }

  buf[len++] = '\r';
  buf[len++] = '\n';
  ut_write_all(buf, (size_t)len);
}

static int ut_send_frame(uint8_t type, uint32_t seq,
                         const uint8_t *payload, uint16_t len)
{
  static uint8_t frame[UT_PAYLOAD_MAX + UT_FRAME_OVER];
  uint32_t crc;
  size_t   n = 0;

  if (len > UT_PAYLOAD_MAX)
    {
      return -EINVAL;
    }

  frame[n++] = UT_MAGIC0;
  frame[n++] = UT_MAGIC1;
  frame[n++] = type;
  frame[n++] = (uint8_t)(seq & 0xff);
  frame[n++] = (uint8_t)((seq >> 8) & 0xff);
  frame[n++] = (uint8_t)((seq >> 16) & 0xff);
  frame[n++] = (uint8_t)((seq >> 24) & 0xff);
  frame[n++] = (uint8_t)(len & 0xff);
  frame[n++] = (uint8_t)((len >> 8) & 0xff);

  if (len > 0)
    {
      memcpy(&frame[n], payload, len);
      n += len;
    }

  crc = ut_crc(0xffffffffu, &frame[2], ((size_t)len) + 7) ^ 0xffffffffu;
  frame[n++] = (uint8_t)(crc & 0xff);
  frame[n++] = (uint8_t)((crc >> 8) & 0xff);
  frame[n++] = (uint8_t)((crc >> 16) & 0xff);
  frame[n++] = (uint8_t)((crc >> 24) & 0xff);

  ut_write_all(frame, n);
  return OK;
}

/* ---------------------------------------------------------------------------
 * Run accounting and reporting
 * ------------------------------------------------------------------------- */

static void ut_report(const char *tag)
{
  struct sf32_usart_stats_s st;
  uint32_t app = g_run.app_bytes;
  uint32_t swdrop;
  int64_t  ms;
  uint32_t kbps_x10;

  /* Snapshot before printing: the report itself is console traffic and would
   * otherwise land in the numbers it is reporting.
   */

  sf32_usart1_stats(&st);

  ms = g_run.start_ms ? (ut_now_ms() - g_run.start_ms) : 0;
  if (ms < 1)
    {
      ms = 1;
    }

  /* kbit/s, scaled by 10 to keep one decimal: payload * 8 / ms */

  kbps_x10 = (uint32_t)(((uint64_t)g_run.payload * 80u) / (uint64_t)ms);

  /* The driver's RDR reads include frame overhead and the control frames, so
   * the apples-to-apples figure is against every byte this task read.  After
   * a drain those two differ only by characters that were pulled out of RDR
   * and then dropped - the software layer loss.
   */

  swdrop = (st.rdr_reads > app) ? (st.rdr_reads - app) : 0;

  ut_reply("UT RESULT %s mode=%s expected=%lu payload=%lu frames=%lu "
           "lost=%lu dup=%lu crc=%lu resync=%lu reason=%s",
           tag, g_run.mode, (unsigned long)g_run.expected,
           (unsigned long)g_run.payload, (unsigned long)g_run.frames,
           (unsigned long)g_run.lost, (unsigned long)g_run.dup,
           (unsigned long)g_run.crcerr, (unsigned long)g_run.resync,
           g_run.reason ? g_run.reason : "unknown");

  ut_reply("UT DRV rdr=%lu app=%lu swdrop=%lu tx=%lu txw=%lu txlost=%lu "
           "txfail=%lu ore=%lu fe=%lu ne=%lu pe=%lu dma=%lu dmadrop=%lu "
           "rdcalls=%lu rdmax=%lu rdeagain=%lu dcalls=%lu "
           "dfull=%lu drxint=%lu "
           "dmaovr=%lu firsterr=0x%08lx "
           "rxoff=%lu rxon=%lu isr=%lu",
           (unsigned long)st.rdr_reads, (unsigned long)app,
           (unsigned long)swdrop, (unsigned long)st.tdr_writes,
           (unsigned long)g_run.tx_written, (unsigned long)g_run.tx_lost,
           (unsigned long)g_run.tx_failures, (unsigned long)st.ore,
           (unsigned long)st.fe, (unsigned long)st.ne,
           (unsigned long)st.pe, (unsigned long)st.dmarx_bytes,
           (unsigned long)st.dmarx_dropped,
           (unsigned long)g_run.rd_calls, (unsigned long)g_run.rd_max,
           (unsigned long)g_run.rd_eagain,
           (unsigned long)st.dmarx_calls, (unsigned long)st.dmarx_ringfull,
           (unsigned long)st.dmarx_rxint,
           (unsigned long)st.dmarx_overwrite,
           (unsigned long)st.first_error,
           (unsigned long)st.rxint_off, (unsigned long)st.rxint_on,
           (unsigned long)st.isr_count);

  ut_reply("UT TIM freq=%lu isr_max=%lu isr_sum=%lu recv_sum=%lu "
           "rxoff_max=%lu isr_gap_max=%lu",
           (unsigned long)st.cycle_freq, (unsigned long)st.isr_max_cyc,
           (unsigned long)st.isr_sum_cyc, (unsigned long)st.recv_sum_cyc,
           (unsigned long)st.rxoff_max_cyc, (unsigned long)st.isr_gap_max_cyc);

  ut_reply("UT APP ms=%ld kbps_x10=%lu", (long)ms,
           (unsigned long)kbps_x10);
  ut_reply("UT END");
}

static void ut_run_start(const char *mode, uint32_t expected, int stall_ms)
{
  strncpy(g_run.mode, mode, sizeof(g_run.mode) - 1);
  g_run.mode[sizeof(g_run.mode) - 1] = '\0';

  g_run.expected  = expected;
  g_run.stall_ms  = stall_ms;
  g_run.payload   = 0;
  g_run.paynow    = 0;
  g_run.frames    = 0;
  g_run.lost      = 0;
  g_run.dup       = 0;
  g_run.crcerr    = 0;
  g_run.resync    = 0;
  g_run.app_bytes = 0;
  g_run.tx_written = 0;
  g_run.tx_lost = 0;
  g_run.tx_failures = 0;
  g_run.rd_calls = 0;
  g_run.rd_max = 0;
  g_run.rd_eagain = 0;
  g_run.reason    = NULL;
  g_run.have_seq  = false;
  g_run.next_seq  = 0;
  g_run.active    = false;
  g_run.running   = true;
  g_run.start_ms  = ut_now_ms();
  g_run.last_ms   = g_run.start_ms;

  sf32_usart1_stats_reset();
}

static void ut_run_finish(void)
{
  g_run.running = false;
  ut_report("RUN");
}

static int ut_refill(int timeout_ms);

/* Drain what is already in the ring, then report.  Bounded on purpose
   (review B1): the drain used to end on a single empty read, which either
   left data in flight or - with a noisy line - could keep the report from
   ever being produced. */

static void ut_drain_and_finish(const char *reason)
{
  int64_t deadline = ut_now_ms() + UT_DRAIN_MAX_MS;

  while (ut_now_ms() < deadline && ut_refill(UT_DRAIN_MS) > 0)
    {
    }

  g_run.reason = reason;
  ut_run_finish();
}

/* ---------------------------------------------------------------------------
 * TX direction: generate frames for the host to verify
 * ------------------------------------------------------------------------- */

static void ut_do_tx(uint32_t frames, uint32_t len)
{
  static uint8_t payload[UT_TX_MAX];
  uint32_t i;
  uint32_t j;

  if (len == 0 || len > UT_TX_MAX)
    {
      ut_reply("UT FAIL reason=bad_tx_len len=%lu", (unsigned long)len);
      return;
    }

  /* A TX run needs its own state, not whatever the previous run left behind
   * (review C2): mode, expected, counters and the write accounting are all
   * reset here, exactly like ut_run_start() does for the receive modes.
   */

  memset(&g_run, 0, sizeof(g_run));
  strncpy(g_run.mode, "tx", sizeof(g_run.mode) - 1);
  g_run.expected = frames * len;
  g_run.frames   = frames;
  g_run.start_ms = ut_now_ms();
  g_run.last_ms  = g_run.start_ms;
  g_run.running  = false;

  sf32_usart1_stats_reset();

  for (i = 0; i < frames; i++)
    {
      for (j = 0; j < len; j++)
        {
          /* Deterministic and position dependent, so a dropped or duplicated
           * byte inside a frame is visible at the host even without the CRC.
           */

          payload[j] = (uint8_t)((i * 31u + j) & 0xff);
        }

      ut_send_frame(UT_TYPE_DATA, i, payload, (uint16_t)len);
    }

  g_run.payload = frames * len;
  g_run.reason  = (g_run.tx_lost == 0) ? "complete" : "tx-incomplete";
  ut_report("TX");
}

/* ---------------------------------------------------------------------------
 * Control frames
 * ------------------------------------------------------------------------- */

static void ut_handle_ctrl(const char *cmd, uint16_t len)
{
  char buf[UT_CTRL_MAX + 1];
  char mode[8];
  unsigned long a = 0;
  unsigned long b = 0;
  struct sf32_usart_stats_s st;

  if (len > UT_CTRL_MAX)
    {
      ut_reply("UT FAIL reason=ctrl_too_long");
      return;
    }

  memcpy(buf, cmd, len);
  buf[len] = '\0';

  if (strcmp(buf, "reset") == 0)
    {
      sf32_usart1_stats_reset();
      ut_reply("UT OK reset");
      return;
    }

  if (strcmp(buf, "stats") == 0)
    {
      sf32_usart1_stats(&st);
      ut_reply("UT DRV rdr=%lu app=%lu tx=%lu ore=%lu fe=%lu ne=%lu pe=%lu "
               "firsterr=0x%08lx rxoff=%lu rxon=%lu isr=%lu",
               (unsigned long)st.rdr_reads, (unsigned long)g_run.app_bytes,
               (unsigned long)st.tdr_writes, (unsigned long)st.ore,
               (unsigned long)st.fe, (unsigned long)st.ne,
               (unsigned long)st.pe, (unsigned long)st.first_error,
               (unsigned long)st.rxint_off, (unsigned long)st.rxint_on,
               (unsigned long)st.isr_count);
      ut_reply("UT TIM freq=%lu isr_max=%lu isr_sum=%lu recv_sum=%lu "
               "rxoff_max=%lu isr_gap_max=%lu",
               (unsigned long)st.cycle_freq, (unsigned long)st.isr_max_cyc,
               (unsigned long)st.isr_sum_cyc,
               (unsigned long)st.recv_sum_cyc,
               (unsigned long)st.rxoff_max_cyc,
               (unsigned long)st.isr_gap_max_cyc);
      ut_reply("UT OK stats");
      return;
    }

  if (sscanf(buf, "run %7s %lu %lu", mode, &a, &b) >= 2)
    {
      if (strcmp(mode, "raw") != 0 && strcmp(mode, "echo") != 0 &&
          strcmp(mode, "stall") != 0)
        {
          ut_reply("UT FAIL reason=bad_mode mode=%s", mode);
          return;
        }

      ut_run_start(mode, (uint32_t)a, (int)b);
      ut_reply("UT OK run mode=%s expected=%lu stall=%lu", mode, a, b);
      return;
    }

  if (sscanf(buf, "tx %lu %lu", &a, &b) == 2)
    {
      ut_do_tx((uint32_t)a, (uint32_t)b);
      return;
    }

  if (strcmp(buf, "clock") == 0)
    {
      /* Sanity check for the cycle counter itself: the harness must not
       * report microseconds derived from a counter it has not validated.
       * A 10 ms sleep should be ~10 ms of cycles; the host prints the ratio.
       */

      uint32_t t0 = up_perf_gettime();
      usleep(10000);
      ut_reply("UT CLOCK freq=%lu usleep10ms_cycles=%lu",
               (unsigned long)up_perf_getfreq(),
               (unsigned long)(up_perf_gettime() - t0));
      ut_reply("UT OK clock");
      return;
    }

  ut_reply("UT FAIL reason=unknown_command cmd=%s", buf);
}

/* ---------------------------------------------------------------------------
 * Frame dispatch
 * ------------------------------------------------------------------------- */

static void ut_data_byte(uint8_t b)
{
  g_run.paynow++;

  /* Echo mode reproduces NSH's readline timing: one write() per byte, taken
   * while the receive path is otherwise idle.  If this is where bytes start
   * disappearing, the loss belongs to the consumer, not to the receiver.
   */

  if (g_run.running && strcmp(g_run.mode, "echo") == 0)
    {
      ut_write_all(&b, 1);
    }

  if (g_run.running && g_run.stall_ms > 0 &&
      (g_run.paynow % UT_STALL_EVERY) == 0)
    {
      usleep((useconds_t)g_run.stall_ms * 1000);
    }
}

static void ut_frame_complete(void)
{
  uint32_t expect = g_parser.crc ^ 0xffffffffu;

  if (g_parser.crcword != expect)
    {
      g_run.crcerr++;
      return;
    }

  if (g_parser.type == UT_TYPE_CTRL)
    {
      ut_handle_ctrl((const char *)g_ctrlbuf, g_ctrllen);
      g_ctrllen = 0;
      return;
    }

  if (g_parser.type != UT_TYPE_DATA)
    {
      return;
    }

  if (!g_run.active)
    {
      g_run.active   = true;
      g_run.have_seq = true;
      g_run.next_seq = g_parser.seq + 1;
    }
  else if (g_parser.seq == g_run.next_seq)
    {
      g_run.next_seq = g_parser.seq + 1;
    }
  else if ((int32_t)(g_parser.seq - g_run.next_seq) > 0)
    {
      g_run.lost    += (uint32_t)((int32_t)(g_parser.seq - g_run.next_seq));
      g_run.next_seq = g_parser.seq + 1;
    }
  else
    {
      g_run.dup++;
    }

  g_run.frames++;
  g_run.payload += g_parser.len;
  g_run.last_ms  = ut_now_ms();
}

static void ut_parse_byte(uint8_t b)
{
  /* Counted here, not per read(): a refill can contain the control frame and
   * the data that follows it, and the driver counters are cleared while the
   * control frame is being handled.  Counting at the parser keeps "bytes this
   * task consumed" on the same side of that instant as "bytes the driver
   * pulled out of RDR".
   */

  if (g_run.running)
    {
      g_run.app_bytes++;
    }

  switch (g_parser.state)
    {
      case UT_ST_MAGIC0:
        if (b == UT_MAGIC0)
          {
            g_parser.state = UT_ST_MAGIC1;
          }
        else
          {
            g_run.resync++;
          }
        break;

      case UT_ST_MAGIC1:
        if (b == UT_MAGIC1)
          {
            g_parser.state = UT_ST_TYPE;
          }
        else
          {
            g_run.resync++;
            g_parser.state = (b == UT_MAGIC0) ? UT_ST_MAGIC1 : UT_ST_MAGIC0;
          }
        break;

      case UT_ST_TYPE:
        g_parser.type   = b;
        g_parser.crc    = ut_crc_byte(0xffffffffu, b);
        g_parser.state  = UT_ST_SEQ;
        g_parser.seq    = 0;
        g_parser.got    = 0;
        g_ctrllen       = 0;
        break;

      case UT_ST_SEQ:
        g_parser.crc  = ut_crc_byte(g_parser.crc, b);
        g_parser.seq |= (uint32_t)b << (8 * g_parser.got);
        if (++g_parser.got == 4)
          {
            g_parser.state = UT_ST_LEN;
            g_parser.got   = 0;
            g_parser.len   = 0;
          }
        break;

      case UT_ST_LEN:
        g_parser.crc = ut_crc_byte(g_parser.crc, b);
        g_parser.len = (uint16_t)(g_parser.len | ((uint16_t)b << (8 * g_parser.got)));
        if (++g_parser.got == 2)
          {
            g_parser.got = 0;
            if (g_parser.len > UT_PAYLOAD_MAX)
              {
                /* Not a frame this harness can have produced: drop it and
                 * hunt for the next magic instead of trusting the length.
                 */

                g_run.resync++;
                g_parser.state = UT_ST_MAGIC0;
              }
            else if (g_parser.len == 0)
              {
                g_parser.state  = UT_ST_CRC;
                g_parser.crcgot = 0;
                g_parser.crcword = 0;
              }
            else
              {
                g_parser.state = UT_ST_PAYLOAD;
                g_parser.got   = 0;
              }
          }
        break;

      case UT_ST_PAYLOAD:
        g_parser.crc = ut_crc_byte(g_parser.crc, b);

        if (g_parser.type == UT_TYPE_CTRL)
          {
            if (g_ctrllen < UT_CTRL_MAX)
              {
                g_ctrlbuf[g_ctrllen++] = b;
              }
          }
        else
          {
            ut_data_byte(b);
          }

        if (++g_parser.got >= g_parser.len)
          {
            g_parser.state   = UT_ST_CRC;
            g_parser.crcgot  = 0;
            g_parser.crcword = 0;
          }
        break;

      case UT_ST_CRC:
        g_parser.crcword |= (uint32_t)b << (8 * g_parser.crcgot);
        if (++g_parser.crcgot == 4)
          {
            ut_frame_complete();
            g_parser.state = UT_ST_MAGIC0;
            g_parser.seq   = 0;
            g_parser.len   = 0;
          }
        break;

      default:
        g_parser.state = UT_ST_MAGIC0;
        break;
    }
}

/* ---------------------------------------------------------------------------
 * Main loop
 * ------------------------------------------------------------------------- */

/* uart_register() gives a console ECHO | ICANON | ISIG and ICRNL/ONLCR by
 * default (nuttx/drivers/serial/serial.c, uart_register()): the driver echoes
 * every received character and read() only returns on a newline.  That is the
 * behaviour NSH runs on, and for a binary measurement it has to go, otherwise
 * the harness measures the line discipline (echo traffic, CR->LF rewrite,
 * frame destroyed at the first 0x0a) instead of the receiver.
 *
 * Clearing the flags at run time - rather than not setting them at
 * registration - keeps the shipped console unchanged and makes this image's
 * departure explicit and reversible.
 */

static int ut_termios_raw(void)
{
  struct termios raw;

  if (tcgetattr(g_fd, &g_console_tio) < 0)
    {
      return -1;
    }

  raw = g_console_tio;

  raw.c_lflag &= ~(ECHO | ECHOE | ECHOK | ECHONL | ICANON | ISIG | IEXTEN);
  raw.c_iflag &= ~(ICRNL | INLCR | IGNCR | IXON | IXOFF | IXANY |
                   BRKINT | PARMRK | ISTRIP);
  raw.c_oflag &= ~(OPOST);
  raw.c_cflag |= CS8;

  return tcsetattr(g_fd, TCSANOW, &raw);
}

static void ut_trace(const uint8_t *buf, ssize_t n);

static int ut_refill(int timeout_ms)
{
  ssize_t n;
  ssize_t i;

  /* Deliberately no poll(): the read path here is a plain non-blocking read
   * plus a short sleep.  poll() on this port did not report POLLIN (the
   * harness sat silent with bytes waiting), and a measurement harness must not
   * depend on a notification path it is supposed to be measuring around.
   */

  n = read(g_fd, g_rxchunk, sizeof(g_rxchunk));
  g_run.rd_calls++;
  if (n <= 0)
    {
      if (n < 0 && errno == EAGAIN)
        {
          g_run.rd_eagain++;
        }

      if (n < 0 && (errno == EAGAIN || errno == EINTR))
        {
          usleep((useconds_t)timeout_ms * 100);
        }

      return 0;
    }

  if ((uint32_t)n > g_run.rd_max)
    {
      g_run.rd_max = (uint32_t)n;
    }

  for (i = 0; i < n; i++)
    {
      ut_parse_byte(g_rxchunk[i]);
    }

  ut_trace(g_rxchunk, n);

  return (int)n;
}

static void ut_trace(const uint8_t *buf, ssize_t n)
{
  static int budget = 3;
  int i;

  if (budget <= 0)
    {
      return;
    }

  budget--;

  char line[96];
  int off = snprintf(line, sizeof(line), "UT DBG read n=%d:", (int)n);

  for (i = 0; i < n && i < 16 && off < (int)sizeof(line) - 4; i++)
    {
      off += snprintf(&line[off], sizeof(line) - off, " %02x", buf[i]);
    }

  line[off] = '\0';
  ut_reply("%s", line);
}

int uarttest_main(int argc, char *argv[])
{
  int64_t now;

  (void)argc;
  (void)argv;

  memset(&g_parser, 0, sizeof(g_parser));
  memset(&g_run, 0, sizeof(g_run));
  g_parser.state = UT_ST_MAGIC0;

  g_fd = open("/dev/console", O_RDWR | O_NONBLOCK);
  if (g_fd < 0)
    {
      /* Nothing else can report this: without the console there is no output
       * path.  Returning would leave the init thread dead, which is honest -
       * the image is useless without the port.
       */

      return 1;
    }

  /* Report the console's default discipline before changing it, so the log
   * shows what NSH normally runs on, then switch to raw for the measurement.
   */

  if (ut_termios_raw() < 0)
    {
      ut_reply("UT FAIL reason=termios_raw_failed (line discipline still"
               " echoes; results would measure it, not the receiver)");
    }
  else
    {
      ut_reply("UT TERM console_default lflag=0x%04x iflag=0x%04x "
               "oflag=0x%04x -> raw",
               (unsigned)g_console_tio.c_lflag,
               (unsigned)g_console_tio.c_iflag,
               (unsigned)g_console_tio.c_oflag);
    }

  ut_reply("UT READY uarttest baud=%lu", (unsigned long)CONFIG_SF32_USART1_BAUD);
  ut_reply("UT NOTE single_consumer=init_task nsh=off");

  for (; ; )
    {
      ut_refill(UT_POLL_MS);

      if (!g_run.running)
        {
          continue;
        }

      now = ut_now_ms();

      if (g_run.payload >= g_run.expected && g_run.expected > 0)
        {
          ut_drain_and_finish("complete");
        }
      else if (g_run.payload > 0 && (now - g_run.last_ms) > UT_QUIET_MS)
        {
          /* Line went quiet with payload missing: report what did arrive
           * rather than hanging forever.
           */

          ut_drain_and_finish("quiet");
        }
      else if (g_run.app_bytes > (g_run.expected + 65536))
        {
          /* Far more bytes arrived than the payload should have needed, yet
           * the intact-payload counter did not reach the target: every frame
           * is being damaged.
           */

          ut_drain_and_finish("no-valid-frame");
        }
      else if ((now - g_run.start_ms) > UT_RUN_MAX_MS)
        {
          /* Absolute deadline, independent of payload growth (review B1).
           * Without it a run that never completes a single CRC-valid frame
           * would stay "running" forever and produce no report at all.
           */

          ut_drain_and_finish("deadline");
        }
    }

  return 0;
}

#endif /* CONFIG_SF32_UART_TEST */
