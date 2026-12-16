/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 HCI on H2L/L2H mailbox channel zero. Single HCPU. */
#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/clock.h>
#include <nuttx/semaphore.h>
#include <nuttx/mutex.h>
#include <nuttx/wdog.h>
#include <nuttx/wqueue.h>
#include <nuttx/wireless/bluetooth/bt_driver.h>
#include <nuttx/power/pm.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "arm_internal.h"
#include "nvic.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_pm.h"

#define H2L                0x50082000u
#define L2H                0x40002000u
#define MB_IER             0x00u
#define MB_ITR             0x04u
#define MB_ICR             0x08u
#define MB_ISR             0x0cu
#define LP_REQ             (1u << 0)
#define MB_SIZE            512
#define RING_SIZE          (MB_SIZE - 20)
#define TX                 ((struct ipc_s *)0x2007fe00u)
#define RX                 ((struct ipc_s *)0x20413a00u)
#define ALIAS              0x0a000000u

struct ipc_s
{
  uint32_t read_buf;
  uint32_t write_buf;
  volatile uint32_t rd;
  volatile uint32_t wr;
  volatile int16_t size;
  uint16_t pad;
  uint8_t data[RING_SIZE];
};

_Static_assert(sizeof(struct ipc_s) == MB_SIZE, "SiFli ring layout");

extern int sf32_radio_boot(void);
extern void sf32_radio_halt(void);
static sem_t g_rx = SEM_INITIALIZER(0);
static volatile unsigned int g_irqs;
static unsigned int g_reports;
static mutex_t g_lock = NXMUTEX_INITIALIZER;
static volatile bool g_started;
static volatile bool g_ready;
static unsigned int g_interval;
static unsigned int g_cmds;

static volatile bool g_host;
static volatile bool g_pending;
static volatile uint32_t g_errors;
static uint32_t g_input;
static uint32_t g_output;
static struct work_s g_work;
static struct wdog_s g_cal_timer;

static void hci_rx(void *arg);
static struct bt_driver_s g_hci;

static void schedule_rx(void)
{
  /* Only the worker may touch LP-domain registers. Pin the domain on
   * the HP side immediately so standby cannot reset its ring first.
   */

  g_pending = true;
  modifyreg32(HP_ISSR, 0, LP_REQ);
  if (work_queue(LPWORK, &g_work, hci_rx, NULL, 0) < 0)
    {
      /* Do not drop the request underneath a preempted sender.
       * Leave the IRQ disabled. close() can safely reset the controller.
       */

      g_errors++;
      g_pending = false;
      g_ready = false;
    }
}

static void calibration_timeout(wdparm_t arg)
{
  /* The external calibration routine contains unbounded hardware polls.
   * An incomplete RF calibration must not be used to start the controller.
   */

  extern void sf32_cal_fault(int line);
  sf32_cal_fault(__LINE__);
}

static void barrier(void)
{
  __asm__ volatile ("dmb sy" ::: "memory");
}

static void wait_lp(unsigned int ticks)
{
  uint32_t start = getreg32(HP_GTIM);
  while ((uint32_t)(getreg32(HP_GTIM) - start) < ticks)
    {
    }
}

static int wake_lp(void)
{
  uint32_t start = getreg32(HP_GTIM);
  modifyreg32(HP_ISSR, 0, LP_REQ);
  wait_lp(9);
  while (!(getreg32(HP_ISSR) & LP_ACTIVE))
    {
      if ((uint32_t)(getreg32(HP_GTIM) - start) > 3277)
        {
          return -ETIMEDOUT;
        }
    }

  wait_lp(2);
  return (getreg32(HP_ISSR) & LP_ACTIVE) ? 0 : -EAGAIN;
}

static void release_lp(void)
{
  irqstate_t flags = up_irq_save();
  barrier();
  if (!g_pending)
    {
      modifyreg32(HP_ISSR, LP_REQ, 0);
    }

  up_irq_restore(flags);
}

static void dump_ipc(void)
{
  printf("IPC issr=%08lx lpmr=%08lx lpwer=%08lx lpwsr=%08lx "
         "lprcc=%08lx/%08lx tx=%08lx/%08lx rx=%08lx/%08lx\n",
         getreg32(HP_ISSR), getreg32(LP_PMR), getreg32(LP_WER),
         getreg32(LP_WER + 4), getreg32(0x40000004), getreg32(0x40000014),
         getreg32(H2L), getreg32(H2L + MB_ISR), getreg32(L2H),
         getreg32(L2H + MB_ISR));
  printf("RING tx=%08lx/%08lx rx=%08lx/%08lx size=%d "
         "rd=%08lx wr=%08lx\n", TX->rd, TX->wr, RX->rd, RX->wr,
         RX->size, RX->read_buf, RX->write_buf);
}

static int ring_count(struct ipc_s *ring)
{
  uint32_t wr = ring->wr;
  uint32_t rd = ring->rd;
  int i = wr >> 16;
  int j = rd >> 16;
  int n;
  barrier();
  if (ring->size != RING_SIZE || i >= RING_SIZE || j >= RING_SIZE)
    {
      return -EIO;
    }

  n = i - j;
  if ((wr ^ rd) & 0xffff)
    {
      n += RING_SIZE;
    }

  return n >= 0 && n <= RING_SIZE ? n : -EIO;
}

static uint32_t advance(uint32_t cursor)
{
  if ((cursor >> 16) + 1 == RING_SIZE)
    {
      return ~cursor & 0xffff;
    }

  return cursor + 0x10000;
}

static int send_packet(const uint8_t *packet, unsigned int length)
{
  int n = ring_count(TX);
  uint32_t wr = TX->wr;

  if (n < 0 || length > RING_SIZE - n)
    {
      return -EBUSY;
    }

  for (unsigned int i = 0; i < length; i++)
    {
      TX->data[wr >> 16] = packet[i];
      wr = advance(wr);
    }

  barrier();
  TX->wr = wr;
  barrier();
  putreg32(1, H2L + MB_ITR);
  return OK;
}

static int get_byte(uint8_t *b)
{
  int n = ring_count(RX);
  if (n > 0)
    {
      uint32_t rd = RX->rd;
      *b = RX->data[rd >> 16];
      barrier();
      RX->rd = advance(rd);
    }

  return n;
}

/* LPSYS can power down between packets. The level IRQ only disables
 * itself and signals a waiter. Do not read L2H, LP RAM or even LP AON
 * in this ISR. All access is under the task's verified HP2LP request.
 */

static int mailbox_irq(int irq, void *context, void *arg)
{
  up_disable_irq(SF32_IRQ_LCPU2HCPU);
  g_irqs++;
  if (g_host)
    {
      schedule_rx();
    }
  else
    {
      nxsem_post(&g_rx);
    }

  return OK;
}

static void mailbox_arm(void)
{
  irqstate_t flags = up_irq_save();
  up_disable_irq(SF32_IRQ_LCPU2HCPU);
  nxsem_reset(&g_rx, 0);
  putreg32(1, L2H + MB_ICR);
  __asm__ volatile ("dsb sy" ::: "memory");
  putreg32(1u << (SF32_IRQN_LCPU2HCPU % 32),
           NVIC_IRQ_CLRPEND(SF32_IRQN_LCPU2HCPU));
  up_enable_irq(SF32_IRQ_LCPU2HCPU);
  up_irq_restore(flags);
}

/* Match the response to its opcode, consuming asynchronous events in
 * order. Never log raw scan data or addresses of nearby devices.
 */

static int command(uint16_t opcode, const uint8_t *data, uint8_t length)
{
  uint8_t pkt[260] = {1, opcode, opcode >> 8, length};
  uint32_t start = getreg32(HP_GTIM);
  unsigned int used = 0;
  int rc;

  if (length)
    {
      memcpy(pkt + 4, data, length);
    }

  mailbox_arm();
  rc = send_packet(pkt, length + 4);
  if (rc < 0)
    {
      return rc;
    }

  while ((uint32_t)(getreg32(HP_GTIM) - start) < 32768)
    {
      int n = get_byte(&pkt[used]);
      if (n < 0)
        {
          return n;
        }

      if (!n)
        {
          mailbox_arm();
          if (ring_count(RX) == 0)
            {
              nxsem_tickwait_uninterruptible(&g_rx, MSEC2TICK(100));
            }

          continue;
        }

      used++;
      if (used == 1 && pkt[0] != 4)
        {
          return -EPROTO;
        }

      if (used >= 3 && used == 3u + pkt[2])
        {
          if (used >= 7 && pkt[1] == 0x0e &&
              pkt[4] == (opcode & 255) && pkt[5] == opcode >> 8)
            {
              g_cmds++;
              mailbox_arm();
              if (pkt[6])
                {
                  printf("HCI opcode=%04x status=%02x\n", opcode, pkt[6]);
                  return -EIO;
                }

              if (opcode == 0x1001 && used == 15)
                {
                  printf("HCI version=%02x revision=%02x%02x vendor=%02x%02x\n",
                         pkt[7], pkt[9], pkt[8], pkt[12], pkt[11]);
                }

              return OK;
            }

          if (used >= 5 && pkt[1] == 0x3e && pkt[3] == 2)
            {
              g_reports += pkt[4];
            }

          used = 0;
        }
    }

  printf("Timeout op=%04x used=%u\n", opcode, used);
  dump_ipc();
  return -ETIMEDOUT;
}

static int start_controller(void)
{
  int ret;
  uint32_t start = getreg32(HP_GTIM);

  printf("BOOT lp=%08lx pmr=%08lx\n", getreg32(HP_ISSR), getreg32(LP_PMR));
  fflush(stdout);
  ret = wd_start(&g_cal_timer, MSEC2TICK(3000), calibration_timeout, 0);
  if (ret < 0)
    {
      return ret;
    }

  ret = sf32_radio_boot();
  wd_cancel(&g_cal_timer);
  if (ret < 0)
    {
      return ret;
    }

  printf("CAL ok ticks=%lu\n", getreg32(HP_GTIM) - start);
  fflush(stdout);
  memset(TX, 0, sizeof(*TX));
  memset(RX, 0, sizeof(*RX));
  TX->read_buf = (uint32_t)TX->data + ALIAS;
  TX->write_buf = (uint32_t)TX->data;
  TX->size = RING_SIZE;
  putreg32(1, H2L + MB_ICR);
  putreg32(1, H2L + MB_IER);
  putreg32(1, L2H + MB_ICR);
  putreg32(1, L2H + MB_IER);
  modifyreg32(LP_WER, 0, (1u << 6) | (1u << 7));
  barrier();
  ret = irq_attach(SF32_IRQ_LCPU2HCPU, mailbox_irq, NULL);
  if (ret)
    {
      return ret;
    }

  mailbox_arm();
  g_started = true;
  putreg32(0, LP_PMR);
  /* The ROM announces readiness through a vendor event. The level
   * interrupt can precede this wait. Do not poll LP during the boot.
   */

  ret = nxsem_tickwait_uninterruptible(&g_rx, MSEC2TICK(500));
  if (ret < 0 || RX->size != RING_SIZE || ring_count(RX) < 7)
    {
      return -ENODEV;
    }

  ret = command(0x0c03, NULL, 0);
  if (!ret)
    {
      ret = command(0x1001, NULL, 0);
    }

  if (!ret)
    {
      ret = command(0x1009, NULL, 0);
    }

  g_ready = ret == 0;
  return ret;
}

static int advertising(unsigned int ms)
{
  static const uint8_t address[6] = {0x84, 0x57, 0x51, 0x0a, 0x57, 0xc2};
  uint8_t params[15] = {0};
  uint8_t data[32] = {0};
  uint32_t units = (ms * 8 + 2) / 5;
  uint8_t on = 0;
  int ret = OK;

  if (g_interval)
    {
      ret = command(0x200a, &on, 1);
      if (!ret)
        {
          g_interval = 0;
        }
    }

  if (!ms || ret)
    {
      return ret;
    }

  params[0] = params[2] = units;
  params[1] = params[3] = units >> 8;
  params[4] = 3;
  params[5] = 1;
  params[13] = 7;
  data[1] = 2;
  data[2] = 1;
  data[3] = 6;
  data[4] = 1 + strlen("Vela57-PM");
  data[5] = 9;
  memcpy(data + 6, "Vela57-PM", strlen("Vela57-PM"));
  data[0] = 5 + strlen("Vela57-PM");
  ret = command(0x2005, address, sizeof(address));
  if (!ret)
    {
      ret = command(0x2006, params, sizeof(params));
    }

  if (!ret)
    {
      ret = command(0x2008, data, sizeof(data));
    }

  if (!ret)
    {
      on = 1;
      ret = command(0x200a, &on, 1);
    }

  if (!ret)
    {
      g_interval = ms;
    }

  return ret;
}

/* Bounded passive scan. Release both the PM lock and LP request while
 * awaiting a report. sfpm auto lets the PM governor deep-sleep until
 * the first report or the NuttX timeout. No periodic host polling.
 */

static int scan(unsigned int ms)
{
  static const uint8_t events[8] = {0xff, 0xff, 0xfb, 0xff,
                                    0x07, 0xf8, 0xbf, 0x3d};
  static const uint8_t le_mask[8] = {2};
  static const uint8_t params[] = {0, 0x90, 1, 0x04, 0, 0, 0};
  uint8_t enable[2] = {1, 1};
  unsigned int reports = g_reports;
  uint32_t t;
  int wait;
  int ret;

  if (g_interval)
    {
      return -EBUSY;
    }

  ret = command(0x0c01, events, 8);
  if (!ret)
    {
      ret = command(0x2001, le_mask, 8);
    }

  if (!ret)
    {
      ret = command(0x200b, params, sizeof(params));
    }

  if (!ret)
    {
      ret = command(0x200c, enable, sizeof(enable));
    }

  if (ret)
    {
      return ret;
    }

  t = getreg32(HP_GTIM);
  wait = 0;
  if (ring_count(RX) == 0 && reports == g_reports)
    {
      release_lp();
      pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
      wait = nxsem_tickwait_uninterruptible(&g_rx, MSEC2TICK(ms));
      pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
      ret = wake_lp();
      if (ret < 0)
        {
          g_ready = false;
          return ret;
        }
    }

  enable[0] = enable[1] = 0;
  ret = command(0x200c, enable, sizeof(enable));
  printf("SCAN wait=%d ticks=%lu reports=%u\n", wait,
         getreg32(HP_GTIM) - t, g_reports - reports);
  return ret;
}

bool sf32_bt_host_busy(void)
{
  return g_host;
}

bool sf32_bt_online(void)
{
  return g_started;
}

static void shutdown_controller(void)
{
  up_disable_irq(SF32_IRQ_LCPU2HCPU);
  irq_detach(SF32_IRQ_LCPU2HCPU);
  sf32_radio_halt();
  g_started = false;
  g_ready = false;
  g_interval = 0;
}

/* NuttX /dev/ttyHCI0. The host and the NSH radio test are mutually
 * exclusive owners. Keep transport state across task switches and Deep.
 * LE command/event and ACL frames are supported. The 492-byte hardware
 * queue is the limit for an atomic outbound H4 packet.
 */

static uint8_t g_packet[1029];
static unsigned int g_used;
static unsigned int g_need;

static void hci_byte(uint8_t b)
{
  unsigned int n = g_used++;

  if (n < sizeof(g_packet))
    {
      g_packet[n] = b;
    }

  if (!n)
    {
      g_need = 0;
      if (b < 2 || b > 5)
        {
          g_errors++;
          g_used = 0;
        }
    }
  else if (g_packet[0] == 4 && n == 2)
    {
      g_need = 3u + b;
    }
  else if (g_packet[0] == 3 && n == 3)
    {
      g_need = 4u + b;
    }
  else if ((g_packet[0] == 2 || g_packet[0] == 5) && n == 4)
    {
      unsigned int len = g_packet[3] | (b << 8);
      g_need = 5u + (g_packet[0] == 5 ? len & 0x3fff : len);
    }

  if (g_used && g_used == g_need)
    {
      enum bt_buf_type_e type = g_packet[0] == 4 ? BT_EVT : BT_ACL_IN;
      if ((g_packet[0] != 4 && g_packet[0] != 2) ||
          g_used > sizeof(g_packet) ||
          g_hci.receive(&g_hci, type, g_packet + 1, g_used - 1) < 0)
        {
          g_errors++;
        }
      else
        {
          g_input++;
        }

      g_used = 0;
    }
}

static void hci_rx(void *arg)
{
  uint8_t b;
  int ret;

  nxmutex_lock(&g_lock);
  if (!g_host || !g_pending)
    {
      nxmutex_unlock(&g_lock);
      return;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  ret = wake_lp();
  if (!ret)
    {
      /* Clear the level first. A producer racing the drain either leaves
       * bytes in the ring or latches another interrupt. Bound each turn.
       */

      putreg32(1, L2H + MB_ICR);
      barrier();
      for (unsigned int i = 0; i < 2 * RING_SIZE; i++)
        {
          ret = get_byte(&b);
          if (ret <= 0)
            {
              break;
            }

          hci_byte(b);
        }
    }

  irqstate_t flags = up_irq_save();
  g_pending = false;
  if (ret < 0)
    {
      g_ready = false;
      g_errors++;
    }
  else if (ret > 0)
    {
      schedule_rx();
    }
  else
    {
      up_enable_irq(SF32_IRQ_LCPU2HCPU);
    }

  release_lp();
  up_irq_restore(flags);
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  nxmutex_unlock(&g_lock);
}

static int hci_open(struct bt_driver_s *dev)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_started)
    {
      nxmutex_unlock(&g_lock);
      return -EBUSY;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  ret = wake_lp();
  if (!ret)
    {
      ret = start_controller();
      if (ret < 0)
        {
          shutdown_controller();
        }
      else
        {
          g_used = 0;
          g_host = true;
        }
    }

  release_lp();
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  nxmutex_unlock(&g_lock);
  return ret;
}

static int hci_send(struct bt_driver_s *dev, enum bt_buf_type_e type,
                    void *data, size_t len)
{
  uint8_t frame[RING_SIZE];
  int ret;

  if (type != BT_CMD && type != BT_ACL_OUT)
    {
      return -EOPNOTSUPP;
    }

  if (len > sizeof(frame) - 1)
    {
      return -EMSGSIZE;
    }

  frame[0] = type == BT_CMD ? 1 : 2;
  memcpy(frame + 1, data, len);
  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (!g_host || !g_ready)
    {
      nxmutex_unlock(&g_lock);
      return -ENODEV;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  ret = wake_lp();
  if (!ret)
    {
      ret = send_packet(frame, len + 1);
      if (!ret)
        {
          g_output++;
        }
    }

  release_lp();
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  nxmutex_unlock(&g_lock);
  return ret < 0 ? ret : (int)len;
}

static void hci_close(struct bt_driver_s *dev)
{
  nxmutex_lock(&g_lock);
  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  up_disable_irq(SF32_IRQ_LCPU2HCPU);
  g_host = false;
  g_pending = false;
  work_cancel(LPWORK, &g_work);
  if (wake_lp() == 0)
    {
      shutdown_controller();
    }
  else
    {
      /* Keep Hibernate vetoed. An explicit sfbt off can retry. */

      g_ready = false;
      g_errors++;
    }

  release_lp();
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  nxmutex_unlock(&g_lock);
}

static struct bt_driver_s g_hci =
{
  .open = hci_open,
  .send = hci_send,
  .close = hci_close,
};

int sf32_bt_register(void)
{
  return bt_driver_register(&g_hci);
}

int sf32_bt_control(int op, unsigned int ms)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_host)
    {
      ret = -EBUSY;
      goto out;
    }

  if (!g_started && op != 1)
    {
      ret = op == 0 || op == 3 ? 0 : -ENODEV;
      goto out;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  ret = wake_lp();
  if (!ret)
    {
      if (!g_started)
        {
          ret = start_controller();
          if (ret)
            {
              shutdown_controller();
            }
        }
      else if (op == 3)
        {
          ret = g_ready ? advertising(0) : OK;
          shutdown_controller();
        }
      else if (!g_ready)
        {
          ret = -ENODEV;
        }
      else if (op == 2)
        {
          ret = advertising(ms);
        }
      else if (op == 4)
        {
          ret = scan(ms);
        }
      else
        {
          ret = command(0x1001, NULL, 0);
        }
    }

  release_lp();
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
out:
  printf("BT rc=%d online=%d ready=%d adv=%u cmds=%u issr=%08lx "
         "irq=%u reports=%u host=%d in=%lu out=%lu errors=%lu\n",
         ret, g_started, g_ready, g_interval, g_cmds, getreg32(HP_ISSR),
         g_irqs, g_reports, g_host, g_input, g_output, g_errors);
  nxmutex_unlock(&g_lock);
  return ret;
}
