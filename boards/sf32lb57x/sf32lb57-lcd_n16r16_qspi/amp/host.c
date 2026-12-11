/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/semaphore.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "amp.h"

enum placement { ON_HCPU, ON_ACPU, ON_BOTH };
extern const uint8_t sf57_worker_start[], sf57_worker_end[];
int amp_coremark_entry(int argc, char **argv);
ee_u32 default_num_contexts;

static enum placement placement;
static uint8_t hcpu_workspace[TOTAL_DATA_SIZE] __attribute__((aligned(32)));
static sem_t completion;
static unsigned allocations, starts;
static uint32_t sequence;
static volatile uint32_t host_irqs;
static volatile clock_t irq_tick;
static clock_t launch_tick, local_start, local_end;
static uint64_t begin_us, end_us;
static bool run_error;

static uint64_t now_us(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
}

static int mailbox_irq(int irq, void *context, void *arg)
{
  if (MB_PENDING(C4_BASE) & DOORBELL)
    {
      MB_CLEAR(C4_BASE) = DOORBELL;
      amp_barrier();
      irq_tick = clock_systime_ticks();
      host_irqs++;
      nxsem_post(&completion);
    }
  return 0;
}

static int await_reply(unsigned seconds, bool boot)
{
  int ret = nxsem_tickwait_uninterruptible(&completion, SEC2TICK(seconds));
  amp_barrier();
  if (ret < 0 || REPLY->status != A_READY || (!boot && REPLY->sequence != sequence))
    {
      printf("ACPU reply failed wait=%d ctrl=%08lx status=%08lx seq=%lu/%lu "
             "irq=%lu/%lu C3=%08lx C4=%08lx fault=%08lx addr=%08lx\n",
             ret, (unsigned long)A_CONTROL, (unsigned long)REPLY->status,
             (unsigned long)REPLY->sequence, (unsigned long)sequence,
             (unsigned long)REPLY->rx_irqs, (unsigned long)host_irqs,
             (unsigned long)MB_PENDING(C3_BASE), (unsigned long)MB_PENDING(C4_BASE),
             (unsigned long)REPLY->fault_status, (unsigned long)REPLY->fault_address);
      return ret < 0 ? ret : -EIO;
    }
  return 0;
}

static uint32_t saved_ctrl, saved_c3ier, saved_c4ier;

static void remote_stop(void)
{
  A_CONTROL |= A_RESET | A_WAIT;
  amp_barrier();
  A_CONTROL = (saved_ctrl | A_RESET | A_WAIT) & ~A_ENABLE;
  amp_barrier();
  up_disable_irq(A_IRQn);
  MB_IER(C3_BASE) = saved_c3ier;
  MB_IER(C4_BASE) = saved_c4ier;
  MB_CLEAR(C3_BASE) = DOORBELL;
  MB_CLEAR(C4_BASE) = DOORBELL;
  irq_detach(A_IRQn);
  nxsem_destroy(&completion);
}

static int remote_start(void)
{
  size_t sz = (uintptr_t)sf57_worker_end - (uintptr_t)sf57_worker_start;
  const uint32_t *vectors = (const uint32_t *)sf57_worker_start;
  if (sz < 4u * (A_IRQn + 1) || sz > A_WORK - A_VECTORS ||
      vectors[0] != A_STACK_TOP || !(vectors[1] & 1u) ||
      vectors[1] < A_VECTORS || vectors[1] >= A_VECTORS + sz)
    return -ENOEXEC;
  saved_ctrl = A_CONTROL;
  if ((saved_ctrl & (A_ENABLE | A_RESET)) == A_ENABLE) return -EBUSY;
  int ret = nxsem_init(&completion, 0, 0);
  if (ret < 0) return ret;
  ret = irq_attach(A_IRQn, mailbox_irq, NULL);
  if (ret < 0)
    {
      nxsem_destroy(&completion);
      return ret;
    }
  RCC_ESR1 = MAILBOX_EN;
  amp_barrier();
  saved_c3ier = MB_IER(C3_BASE);
  saved_c4ier = MB_IER(C4_BASE);
  A_CONTROL |= A_RESET | A_WAIT;
  amp_barrier();
  memcpy((void *)A_VECTORS, sf57_worker_start, sz);
  memset((void *)REQUEST, 0, sizeof(*REQUEST));
  memset((void *)REPLY, 0, sizeof(*REPLY));
  sequence = 0;
  host_irqs = 0;
  MB_CLEAR(C4_BASE) = DOORBELL;
  MB_IER(C4_BASE) |= DOORBELL;
  up_enable_irq(A_IRQn);
  amp_barrier();
  A_CONTROL |= A_ENABLE;
  amp_barrier();
  A_CONTROL = (A_CONTROL & ~(A_VTOR_MASK | A_RESET | A_WAIT)) | A_VECTORS;
  amp_barrier();
  A_CONTROL |= A_WAIT;
  amp_barrier();
  ret = await_reply(2, true);
  if (ret < 0) remote_stop();
  return ret;
}

static void send_request(enum amp_operation op)
{
  REQUEST->operation = op;
  REQUEST->sequence = ++sequence;
  amp_barrier();
  MB_TRIGGER(C3_BASE) = DOORBELL;
}

static int probe(void)
{
  printf("ACPU ready vtor=%08lx cpuid=%08lx ccr=%08lx hclk=%lu Hz\n",
         (unsigned long)REPLY->vtor, (unsigned long)REPLY->cpuid,
         (unsigned long)REPLY->ccr, (unsigned long)sf57_hclk_hz());
  unsigned min = UINT32_MAX, max = 0;
  uint32_t sum = 0;
  uint32_t roundtrip_us[100];
  for (unsigned i = 0; i < 100; i++)
    {
      uint64_t before = now_us();
      uint32_t start = CYCCNT;
      send_request(AMP_PING);
      if (await_reply(1, false) < 0) return -EIO;
      uint32_t cycles = CYCCNT - start;
      roundtrip_us[i] = (uint32_t)(now_us() - before);
      if (cycles < min) min = cycles;
      if (cycles > max) max = cycles;
      sum += cycles;
    }
  printf("PING n=100 rx_A=%lu irq_H=%lu rtt_H_cycles_min/avg/max=%u/%lu/%u\n",
         (unsigned long)REPLY->rx_irqs, (unsigned long)host_irqs,
         min, (unsigned long)(sum / 100u), max);
  for (unsigned i = 1; i < 100; i++)
    {
      uint32_t sample = roundtrip_us[i];
      unsigned j = i;
      while (j && roundtrip_us[j - 1] > sample)
        {
          roundtrip_us[j] = roundtrip_us[j - 1];
          j--;
        }
      roundtrip_us[j] = sample;
    }
  printf("PING wall_us_min/p50/p95/max=%lu/%lu/%lu/%lu\n",
         (unsigned long)roundtrip_us[0], (unsigned long)roundtrip_us[49],
         (unsigned long)roundtrip_us[94], (unsigned long)roundtrip_us[99]);
  REQUEST->gate = 0;
  /* Align with a fresh tick even if system time only resolves to 10 ms. */
  uint64_t tick = now_us();
  while (now_us() == tick) {}
  uint64_t t0 = now_us();
  uint32_t h0 = CYCCNT;
  send_request(AMP_CLOCK);
  while (REPLY->clock_started != sequence)
    if (now_us() - t0 > 20000) return -ETIMEDOUT;
  uint64_t elapsed;
  do { elapsed = now_us() - t0; } while (elapsed < 200000);
  uint32_t hcycles = CYCCNT - h0;
  REQUEST->gate = 1;
  amp_barrier();
  if (await_reply(1, false) < 0) return -EIO;
  printf("CLOCK window_us=%lu H_cycles=%lu A_cycles=%lu H_kHz=%lu A_kHz=%lu\n",
         (unsigned long)elapsed, (unsigned long)hcycles, (unsigned long)REPLY->cycles,
         (unsigned long)((uint64_t)hcycles * 1000 / elapsed),
         (unsigned long)((uint64_t)REPLY->cycles * 1000 / elapsed));
  return REPLY->cycles && REPLY->rx_irqs == 101 && host_irqs == 102 ? 0 : -EIO;
}

void portable_init(core_portable *p, int *argc, char *argv[])
{
  p->portable_id = 1;
  allocations = starts = 0;
  default_num_contexts = placement == ON_BOTH ? 2 : 1;
}

void portable_fini(core_portable *p) { p->portable_id = 0; }

void *portable_malloc(size_t size)
{
  if (size != TOTAL_DATA_SIZE || allocations >= 2) return NULL;
  bool remote = (allocations++ == 0) == (placement != ON_HCPU);
  return remote ? (void *)A_WORK : hcpu_workspace;
}

void portable_free(void *p) { (void)p; }
void start_time(void) { begin_us = now_us(); }
void stop_time(void) { end_us = now_us(); }
CORE_TICKS get_time(void) { return (CORE_TICKS)(end_us - begin_us); }
secs_ret time_in_secs(CORE_TICKS us) { return (double)us / 1000000.0; }

ee_u8 core_start_parallel(core_results *r)
{
  if (starts++ == 0 && placement != ON_HCPU)
    {
      REQUEST->context = *r;
      launch_tick = clock_systime_ticks();
      send_request(AMP_ITERATE);
    }
  else
    {
      local_start = clock_systime_ticks();
      iterate(r);
      local_end = clock_systime_ticks();
    }
  return 0;
}

ee_u8 core_stop_parallel(core_results *r)
{
  if (r->memblock[0] == (void *)A_WORK)
    {
      if (await_reply(240, false) < 0)
        {
          r->crclist = r->crcmatrix = r->crcstate = r->crc = 0;
          run_error = true;
          return 1;
        }
      r->crc = REPLY->crc;
      r->crclist = REPLY->crclist;
      r->crcmatrix = REPLY->crcmatrix;
      r->crcstate = REPLY->crcstate;
    }
  bool valid_seed = r->seed1 == 0x3415;
  if (r->crclist != (valid_seed ? 0xe3c1 : 0xe714) ||
      r->crcmatrix != (valid_seed ? 0x0747 : 0x1fd7) ||
      r->crcstate != (valid_seed ? 0x8d84 : 0x8e3a))
    run_error = true;
  return run_error;
}

int main(int argc, char **argv)
{
  enum placement selected = ON_HCPU;
  bool probing = argc == 2 && !strcmp(argv[1], "probe");
  if (!probing)
    {
      if (argc != 4 || (strcmp(argv[2], "perf") && strcmp(argv[2], "valid")))
        goto usage;
      if (!strcmp(argv[1], "hcpu")) selected = ON_HCPU;
      else if (!strcmp(argv[1], "acpu")) selected = ON_ACPU;
      else if (!strcmp(argv[1], "both")) selected = ON_BOTH;
      else goto usage;
      char *end;
      unsigned long n = strtoul(argv[3], &end, 10);
      if (!*argv[3] || *end || n == 0 || n > 60000) goto usage;
    }
  if (sf57_perf_lock() < 0) return 1;
  if (!probing)
    {
      /* The shared port state is protected by the board's clock/bench lock. */
      placement = selected;
    }
  int ret = 0;
  bool remote = probing || placement != ON_HCPU;
  if (remote)
    {
      ret = remote_start();
      if (ret < 0) goto done;
    }
  else if ((A_CONTROL & (A_ENABLE | A_RESET)) == A_ENABLE)
    {
      ret = -EBUSY;
      goto done;
    }
  if (probing) ret = probe();
  else
    {
      char *seed = !strcmp(argv[2], "perf") ? "0" : "0x3415";
      char *args[] = {"ampmark", seed, seed, "0x66", argv[3], NULL};
      printf("RUN mode=%s seed=%s H_work=%p A_work=%p ctrl=%08lx\n",
             argv[1], seed, hcpu_workspace, (void *)A_WORK, (unsigned long)A_CONTROL);
      run_error = false;
      amp_coremark_entry(5, args);
      if (placement != ON_HCPU)
        printf("ACPU iterations=%s launch_tick=%lu reply_irq_tick=%lu rx_A=%lu irq_H=%lu\n",
               argv[3], (unsigned long)launch_tick, (unsigned long)irq_tick,
               (unsigned long)REPLY->rx_irqs, (unsigned long)host_irqs);
      if (placement != ON_ACPU)
        printf("HCPU iterations=%s start_tick=%lu end_tick=%lu\n",
               argv[3], (unsigned long)local_start, (unsigned long)local_end);
      if (run_error || end_us - begin_us < 10000000u) ret = -EIO;
    }
  if (remote) remote_stop();
done:
  sf57_perf_unlock();
  if (ret < 0) printf("ampmark failed %d\n", ret);
  return ret < 0;
usage:
  puts("usage: ampmark probe | ampmark hcpu|acpu|both perf|valid ITERATIONS(1..60000)");
  return 1;
}
