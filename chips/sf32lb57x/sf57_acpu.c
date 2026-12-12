/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x HCPU <-> ACPU. RPMsg Port provides endpoint registration,
 * framing and buffer ownership. The transport keeps a single message in
 * flight in uncached SRAM and uses C3/C4 channel 0 as doorbells.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/kthread.h>
#include <nuttx/mutex.h>
#include <nuttx/nuttx.h>
#include <nuttx/sched.h>
#include <nuttx/semaphore.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/sf57_acpu.h>

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include "arm_internal.h"
#include "rpmsg_port.h"
#include "sf57_regs.h"
#include "acpu/wire.h"

#define SECU_ACPU      AC_MMIO(0x500020acu)
#define AC_WAIT        (1u << 0)
#define AC_RESET       (1u << 3)
#define AC_ENABLE      (1u << 4)
#define AC_VTOR_MASK   0xffffff80u
#define AC_NVIC        (16 + AC_IRQ)
#define MAILBOX_CLOCK  (1u << 1)
#define RCC_ECR1       (SF57_RCC + 0x18)
#define PORT_BYTES     (sizeof(struct rpmsg_port_header_s) + \
                        sizeof(struct rpmsg_hdr) + AC_MAX_DATA + \
                        sizeof(struct rpmsg_timestamp_s))

_Static_assert(SF57_SRAM_BASE + SF57_SRAM_SIZE <= AC_VTOR,
               "ACPU RAM overlaps the HCPU linker region");
_Static_assert(CONFIG_RAM_START + CONFIG_RAM_SIZE <= AC_VTOR,
               "ACPU RAM overlaps the HCPU heap");
_Static_assert(offsetof(struct ac_frame, data) -
               offsetof(struct ac_frame, src) == sizeof(struct rpmsg_hdr),
               "unexpected RPMsg frame layout");

extern const uint8_t sf57_acpu_begin[];
extern const uint8_t sf57_acpu_end[];

struct ac_transport_s
{
  struct rpmsg_port_s port;
  struct rpmsg_endpoint ept;
  rpmsg_port_rx_cb_t receive;
  sem_t event;
  sem_t wake;
  sem_t exited;
  int thread;
  uint32_t saved_ctrl;
  uint32_t saved_c3;
  uint32_t saved_c4;
  uint32_t dst;
  uint32_t result;
  int error;
  bool clock_owned;
  volatile bool online;
  bool busy;
  bool registered;
  bool initialized;
};

static struct ac_transport_s g_ac;
static struct sf57_acpu_status_s g_stats;
static mutex_t g_lock = NXMUTEX_INITIALIZER;

/* Public control requests are synchronous. Guard against both waiting on
 * our own RX thread and reentry from device creation/removal callbacks.
 */

static int ac_lock(void)
{
  if (nxmutex_is_hold(&g_lock) ||
      (g_ac.thread > 0 && g_ac.thread == nxsched_gettid()))
    {
      return -EDEADLK;
    }

  return nxmutex_lock(&g_lock);
}

static const struct rpmsg_port_config_s g_cfg =
{
  .remotecpu = SF57_ACPU_NAME,
  .txnum = 4,
  .rxnum = 4,
  .txlen = PORT_BYTES,
  .rxlen = PORT_BYTES
};

static void ac_register(struct rpmsg_port_s *port, rpmsg_port_rx_cb_t cb)
{
  g_ac.receive = cb;
}

/* Serialise queue draining with the C4 worker. The single credit is
 * returned only after the receiver has copied the matching reply.
 */

static void ac_kick(struct rpmsg_port_s *port)
{
  struct rpmsg_port_header_s *hdr;
  irqstate_t flags = enter_critical_section();

  if (g_ac.online && !g_ac.busy)
    {
      hdr = rpmsg_port_queue_get_buffer(&port->txq, false);
      if (hdr != NULL)
        {
          if (hdr->len < sizeof(*hdr) + sizeof(struct rpmsg_hdr) ||
              hdr->len > sizeof(*hdr) + sizeof(struct rpmsg_hdr) + AC_MAX_DATA)
            {
              rpmsg_port_queue_return_buffer(&port->txq, hdr);
              leave_critical_section(flags);
              return;
            }

          g_ac.busy = true;
          if (++g_stats.tx == 0) g_stats.tx++;
          memcpy((void *)&AC_REQUEST->src, hdr->buf, hdr->len - sizeof(*hdr));
          rpmsg_port_queue_return_buffer(&port->txq, hdr);
          ac_barrier();
          AC_REQUEST->sequence = g_stats.tx;
          ac_barrier();
          AC_TRIGGER(AC_C3) = AC_BIT;
        }
    }

  leave_critical_section(flags);
}

static const struct rpmsg_port_ops_s g_port_ops =
{
  .notify_tx_ready = ac_kick,
  .register_callback = ac_register
};

static int ac_endpoint(struct rpmsg_endpoint *ept, void *data, size_t len,
                       uint32_t src, void *priv)
{
  if (src != g_ac.dst || len != sizeof(g_ac.result))
    {
      g_ac.error = -EPROTO;
    }
  else
    {
      memcpy(&g_ac.result, data, len);
      g_ac.error = OK;
    }

  nxsem_post(&g_ac.event);
  return RPMSG_SUCCESS;
}

static void ac_rx(void)
{
  struct rpmsg_port_s *port = &g_ac.port;
  struct rpmsg_port_header_s *hdr;
  const volatile struct ac_frame *frame = &AC_REPLY->frame;
  unsigned int len = frame->len;
  int error = -EPROTO;

  if (!g_ac.online) return;
  if (AC_REPLY->state != AC_READY || !g_ac.busy ||
      AC_REPLY->accepted != g_stats.tx ||
      frame->sequence != g_stats.tx || frame->dst != AC_REQUEST->src ||
      frame->src != AC_REQUEST->dst || frame->reserved != 0 ||
      len > AC_MAX_DATA)
    {
      goto failed;
    }

  if (frame->src == AC_ECHO || frame->src == AC_CRC32 ||
      frame->src == AC_LOAD)
    {
      hdr = rpmsg_port_queue_get_available_buffer(&port->rxq, false);
      if (hdr == NULL)
        {
          error = -ENOBUFS;
          goto failed;
        }

      len += sizeof(struct rpmsg_hdr);
      hdr->len = sizeof(*hdr) + len;
      memcpy(hdr->buf, (const void *)&frame->src, len);
      rpmsg_port_update_timestamp(&port->rxq, hdr, false);
      g_ac.receive(port, hdr);
    }

  g_ac.busy = false;
  ac_kick(port);
  return;

failed:
  g_ac.error = error;
  nxsem_post(&g_ac.event);
}

/* In this NuttX tree work_queue(..., 0) still waits one system tick.
 * Wake a sleeping thread directly instead. Endpoint callbacks may take
 * locks, so do not dispatch in the C4 ISR. No task exists while stopped.
 */

static int ac_thread(int argc, char *argv[])
{
  while (g_ac.online)
    {
      nxsem_wait_uninterruptible(&g_ac.wake);
      if (g_ac.online) ac_rx();
    }

  nxsem_post(&g_ac.exited);
  return OK;
}

static int ac_interrupt(int irq, void *context, void *arg)
{
  if (AC_PENDING(AC_C4) & AC_BIT)
    {
      AC_CLEAR(AC_C4) = AC_BIT;
      ac_barrier();
      g_stats.irqs_h++;
      nxsem_post(g_ac.online ? &g_ac.wake : &g_ac.event);
    }

  return OK;
}

static void ac_snapshot(void)
{
  g_stats.vtor = AC_REPLY->vtor;
  g_stats.cpuid = AC_REPLY->cpuid;
  g_stats.irqs_a = AC_REPLY->irqs;
  g_stats.accepted = AC_REPLY->accepted;
  g_stats.fault = AC_REPLY->cfsr;
}

/* IRQ, slot and reset ownership are acquired before entering this path.
 * Do not reset the shared mailbox block or change the LCPU's C1/2 routes.
 */

static void ac_release(void)
{
  irqstate_t flags = enter_critical_section();
  up_disable_irq(AC_NVIC);
  g_ac.online = false;
  SECU_ACPU |= AC_RESET | AC_WAIT;
  ac_barrier();
  SECU_ACPU = (g_ac.saved_ctrl | AC_RESET | AC_WAIT) & ~AC_ENABLE;
  ac_barrier();
  AC_IER(AC_C3) = g_ac.saved_c3;
  AC_IER(AC_C4) = g_ac.saved_c4;
  AC_CLEAR(AC_C3) = AC_BIT;
  AC_CLEAR(AC_C4) = AC_BIT;
  ac_barrier();
  leave_critical_section(flags);

  irq_detach(AC_NVIC);
  if (g_ac.thread > 0)
    {
      nxsem_post(&g_ac.wake);
      nxsem_wait_uninterruptible(&g_ac.exited);
      g_ac.thread = 0;
    }

  ac_snapshot();
  if (g_ac.registered) rpmsg_port_unregister(&g_ac.port);
  if (g_ac.initialized) rpmsg_port_uninitialize(&g_ac.port);
  nxsem_destroy(&g_ac.exited);
  nxsem_destroy(&g_ac.wake);
  nxsem_destroy(&g_ac.event);
#ifndef CONFIG_SF57_BLUETOOTH
  if (g_ac.clock_owned) putreg32(MAILBOX_CLOCK, RCC_ECR1);
#endif
  g_stats.running = false;
}

static bool ac_image_valid(void)
{
  const uint32_t *v = (const uint32_t *)sf57_acpu_begin;
  size_t n = (uintptr_t)sf57_acpu_end - (uintptr_t)sf57_acpu_begin;
  if (n < 122 * 4 || n > AC_STACK - AC_VTOR - 4096 || v[0] != AC_STACK)
    {
      return false;
    }

  for (unsigned int i = 1; i < 122; i++)
    {
      if (!(v[i] & 1u) || v[i] < AC_VTOR + 122 * 4 || v[i] >= AC_VTOR + n)
        {
          return false;
        }
    }

  return true;
}

static int ac_start(void)
{
  int ret;

  if (g_stats.running) return -EALREADY;
  if (!ac_image_valid()) return -ENOEXEC;
  if ((SECU_ACPU & (AC_ENABLE | AC_RESET)) == AC_ENABLE) return -EBUSY;

  memset(&g_ac, 0, sizeof(g_ac));
  g_ac.saved_ctrl = SECU_ACPU;
  ret = nxsem_init(&g_ac.event, 0, 0);
  if (ret < 0) return ret;
  ret = irq_attach(AC_NVIC, ac_interrupt, NULL);
  if (ret < 0)
    {
      nxsem_destroy(&g_ac.event);
      return ret;
    }

  nxsem_init(&g_ac.wake, 0, 0);
  nxsem_init(&g_ac.exited, 0, 0);
  g_ac.clock_owned = !(getreg32(SF57_RCC_ENR1) & MAILBOX_CLOCK);
  putreg32(MAILBOX_CLOCK, SF57_RCC_ESR1);
  ac_barrier();
  g_ac.saved_c3 = AC_IER(AC_C3);
  g_ac.saved_c4 = AC_IER(AC_C4);
  SECU_ACPU |= AC_RESET | AC_WAIT;
  ac_barrier();
  memcpy((void *)AC_VTOR, sf57_acpu_begin,
         (uintptr_t)sf57_acpu_end - (uintptr_t)sf57_acpu_begin);
  memset((void *)AC_REQUEST, 0, sizeof(*AC_REQUEST));
  memset((void *)AC_REPLY, 0, sizeof(*AC_REPLY));
  g_stats.irqs_h = 0;
  g_stats.tx = 0;
  AC_CLEAR(AC_C3) = AC_BIT;
  AC_CLEAR(AC_C4) = AC_BIT;
  AC_IER(AC_C4) |= AC_BIT;
  up_enable_irq(AC_NVIC);

  /* SiFli HAL_RCC_ReleaseACPU: arm WAIT again after release so HCPU
   * SYSRESETREQ cannot auto-run the old image before memory is ready.
   */

  ac_barrier();
  SECU_ACPU |= AC_ENABLE;
  ac_barrier();
  SECU_ACPU = (SECU_ACPU & ~(AC_VTOR_MASK | AC_WAIT | AC_RESET)) | AC_VTOR;
  ac_barrier();
  SECU_ACPU |= AC_WAIT;
  ac_barrier();

  ret = nxsem_tickwait_uninterruptible(&g_ac.event, SEC2TICK(1));
  if (ret < 0) goto failed;
  ac_snapshot();
  if (AC_REPLY->state != AC_READY || g_stats.vtor != AC_VTOR ||
      !g_stats.cpuid || AC_REPLY->frame.sequence != 0)
    {
      ret = -EIO;
      goto failed;
    }

  ret = rpmsg_port_initialize(&g_ac.port, &g_cfg, &g_port_ops);
  if (ret < 0) goto failed;
  g_ac.initialized = true;
  g_ac.port.rdev.support_ns = false;
  g_ac.port.rdev.support_ack = false;
  g_ac.online = true;
  g_ac.thread = kthread_create("acpu-rpmsg", CONFIG_RPMSG_WQUEUE_PRIORITY,
                               CONFIG_RPMSG_WQUEUE_STACKSIZE, ac_thread, NULL);
  if (g_ac.thread < 0)
    {
      ret = g_ac.thread;
      goto failed;
    }

  ret = rpmsg_port_register(&g_ac.port, "hcpu");
  if (ret < 0) goto failed;
  g_ac.registered = true;
  ret = rpmsg_create_ept(&g_ac.ept, &g_ac.port.rdev, "sf57-control",
                         AC_CONTROL, AC_ECHO, ac_endpoint, NULL);
  if (ret < 0) goto failed;
  g_stats.running = true;
  g_stats.boots++;
  return OK;

failed:
  if (ret == -ETIMEDOUT) g_stats.timeouts++;
  ac_release();
  return ret;
}

static int ac_transfer(uint32_t dst, const void *data, size_t len,
                       uint32_t *result)
{
  int ret = ac_lock();
  if (ret < 0) return ret;
  if (!g_stats.running)
    {
      ret = -ENODEV;
      goto out;
    }

  g_ac.dst = dst;
  g_ac.error = -EIO;
  ret = rpmsg_trysendto(&g_ac.ept, data, len, dst);
  if (ret < 0)
    {
      ret = -EAGAIN;
      goto out;
    }

  ret = nxsem_tickwait_uninterruptible(&g_ac.event,
          MSEC2TICK(dst == AC_STALL ? 100 : 1000));
  if (ret == OK) ret = dst == AC_STALL ? -EPROTO : g_ac.error;
  if (ret < 0)
    {
      if (ret == -ETIMEDOUT) g_stats.timeouts++;
      ac_release();
      if (dst == AC_STALL && ret == -ETIMEDOUT &&
          g_stats.tx == g_stats.accepted && g_stats.irqs_a && !g_stats.fault &&
          (SECU_ACPU & (AC_ENABLE | AC_RESET | AC_WAIT)) ==
          (AC_RESET | AC_WAIT))
        {
          ret = OK;
        }
    }
  else
    {
      *result = g_ac.result;
    }

out:
  nxmutex_unlock(&g_lock);
  return ret;
}

int sf57_acpu_start(void)
{
  int ret = ac_lock();
  if (ret < 0) return ret;
  ret = ac_start();
  nxmutex_unlock(&g_lock);
  return ret;
}

int sf57_acpu_stop(void)
{
  int ret = ac_lock();
  if (ret < 0) return ret;
  if (g_stats.running) ac_release();
  nxmutex_unlock(&g_lock);
  return OK;
}

int sf57_acpu_status(struct sf57_acpu_status_s *status)
{
  int ret;
  if (!status) return -EINVAL;
  ret = ac_lock();
  if (ret < 0) return ret;
  if (g_stats.running) ac_snapshot();
  *status = g_stats;
  nxmutex_unlock(&g_lock);
  return OK;
}

int sf57_acpu_ping(uint32_t token)
{
  uint32_t echo;
  int ret = ac_transfer(AC_ECHO, &token, sizeof(token), &echo);
  return ret < 0 ? ret : echo == token ? OK : -EBADMSG;
}

int sf57_acpu_crc32(const void *data, size_t len, uint32_t *crc)
{
  if (!data || !crc || !len) return -EINVAL;
  if (len > AC_MAX_DATA) return -EMSGSIZE;
  return ac_transfer(AC_CRC32, data, len, crc);
}

int sf57_acpu_timeout_test(void)
{
  uint32_t value = 0;
  return ac_transfer(AC_STALL, &value, sizeof(value), &value);
}
