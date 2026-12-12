/* SPDX-License-Identifier: Apache-2.0 */
/* The two single-producer/single-consumer queues below are the LCPU ROM
 * ABI. Each peer owns one cursor. The high halfword is a byte offset and
 * the low halfword toggles between 0 and 0xffff on wrap, including an
 * exact end-of-buffer write. The two SRAM windows are non-cacheable.
 */
#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <nuttx/wqueue.h>
#include <nuttx/wireless/bluetooth/bt_driver.h>
#include <arch/chip/bluetooth.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <syslog.h>
#include <sys/param.h>
#include "arm_internal.h"
#include "radio/sf57_controller.h"

#define HP_MAILBOX      0x50082000u
#define LP_MAILBOX      0x40002000u
#define MB_ENABLE       0
#define MB_TRIGGER      4
#define MB_CLEAR        8
#define HCI_CHANNEL     1u
#define H4_COMMAND      1
#define H4_ACL          2
#define H4_SCO          3
#define H4_EVENT        4
#define H4_ISO          5
#define FRAME_CAPACITY  2052  /* At least one full BR/EDR ACL or LE event */

struct sf57_ring_s
{
  uint32_t rd_addr;
  uint32_t wr_addr;
  volatile uint32_t rd;
  volatile uint32_t wr;
  int16_t size;
  uint16_t pad;
  uint8_t bytes[SF57_BT_RING_BYTES - 20];
};

_Static_assert(sizeof(struct sf57_ring_s) == SF57_BT_RING_BYTES,
               "LCPU IPC ABI");
#define RING_SIZE (SF57_BT_RING_BYTES - 20)
#define TX_RING ((struct sf57_ring_s *)SF57_BT_TX_RING)
#define RX_RING ((struct sf57_ring_s *)SF57_BT_RX_RING)

static struct work_s g_rxwork;
static mutex_t g_txlock = NXMUTEX_INITIALIZER;
static volatile bool g_active;
static volatile bool g_fault;
static uint8_t g_frame[FRAME_CAPACITY + 1];
static size_t g_have;
static size_t g_discard;
static bool g_boot_event;

static int sf57_open(struct bt_driver_s *dev);
static int sf57_send(struct bt_driver_s *dev, enum bt_buf_type_e type,
                     void *data, size_t len);
static void sf57_close(struct bt_driver_s *dev);
static struct bt_driver_s g_bt =
{
  .head_reserve = 1,
  .open = sf57_open,
  .send = sf57_send,
  .close = sf57_close,
};

static uint32_t sf57_advance(uint32_t cursor, size_t length)
{
  uint32_t pos = (cursor >> 16) + length;
  if (pos >= RING_SIZE)
    {
      pos -= RING_SIZE;
      cursor ^= 0xffffu;
    }

  return (pos << 16) | (cursor & 0xffffu);
}

/* Validate peer cursors before using them as lengths or SRAM offsets. */
static int sf57_used(uint32_t rd, uint32_t wr)
{
  int r = rd >> 16;
  int w = wr >> 16;
  int length = w - r;
  if (r >= RING_SIZE || w >= RING_SIZE)
    {
      return -EPROTO;
    }

  if ((rd ^ wr) & 0xffff)
    {
      length += RING_SIZE;
    }

  return length < 0 || length > (int)RING_SIZE ? -EPROTO : length;
}

/* Consume only as far as the physical end. The next call handles wrap. */
static int sf57_read(uint8_t *dst, size_t wanted)
{
  uint32_t rd = RX_RING->rd;
  uint32_t wr = RX_RING->wr;
  int used = sf57_used(rd, wr);
  size_t n;
  if (used <= 0)
    {
      return used;
    }

  UP_DMB();
  n = MIN(wanted, MIN((size_t)used, RING_SIZE - (rd >> 16)));
  if (dst != NULL)
    {
      memcpy(dst, RX_RING->bytes + (rd >> 16), n);
    }

  UP_DMB();
  RX_RING->rd = sf57_advance(rd, n);
  return n;
}

static void sf57_receive(void *arg)
{
  while (g_active && !g_fault)
    {
      size_t header = 1;
      size_t total = 1;
      int n;
      if (g_discard)
        {
          n = sf57_read(NULL, g_discard);
          if (n <= 0)
            {
              if (n < 0)
                {
                  g_fault = true;
                }
              return;
            }

          g_discard -= n;
          continue;
        }

      if (g_have)
        {
          switch (g_frame[0])
            {
              case H4_EVENT: header = 3; break;
              case H4_SCO:   header = 4; break;
              case H4_ACL:
              case H4_ISO:   header = 5; break;
              default:
                g_have = 0;
                continue;
            }

          total = header;
          if (g_have >= header)
            {
              size_t length = g_frame[header - 1];
              if (header == 5)
                {
                  length = (length << 8) | g_frame[3];
                  if (g_frame[0] == H4_ISO)
                    {
                      length &= 0x3fff;
                    }
                }

              total += length;
              if (total > sizeof(g_frame) || g_frame[0] == H4_SCO)
                {
                  g_discard = total - g_have;
                  g_have = 0;
                  continue;
                }

              if (total == g_have)
                {
                  /* The 57x ROM emits a vendor Command Complete (0xfc11)
                   * at boot. It consumes no host command credit and must
                   * not complete the host stack's first HCI Reset.
                   */
                  if (g_boot_event && g_frame[0] == H4_EVENT &&
                      g_frame[1] == 0x0e && total >= 7)
                    {
                      g_boot_event = false;
                      if (g_frame[4] == 0x11 && g_frame[5] == 0xfc)
                        {
                          if (g_frame[6] != 0)
                            {
                              syslog(LOG_ERR, "SF57 BT: ROM boot status %u\n",
                                     g_frame[6]);
                              g_fault = true;
                            }

                          g_have = 0;
                          continue;
                        }
                    }

                  enum bt_buf_type_e type = g_frame[0] == H4_EVENT ? BT_EVT :
                    (g_frame[0] == H4_ACL ? BT_ACL_IN : BT_ISO_IN);
                  int ret = g_bt.receive(&g_bt, type, g_frame + 1, total - 1);
                  if (ret == -ENOMEM || ret == -ENOSPC)
                    {
                      work_queue(LPWORK, &g_rxwork, sf57_receive, NULL, 1);
                      return;
                    }

                  g_have = 0;
                  continue;
                }
            }
        }

      n = sf57_read(g_frame + g_have, total - g_have);
      if (n <= 0)
        {
          if (n < 0)
            {
              g_fault = true;
              syslog(LOG_ERR, "SF57 BT: invalid RX cursor\n");
            }

          return;
        }

      g_have += n;
    }
}

static int sf57_interrupt(int irq, void *context, void *arg)
{
  putreg32(HCI_CHANNEL, LP_MAILBOX + MB_CLEAR);
  if (g_active)
    {
      work_queue(LPWORK, &g_rxwork, sf57_receive, NULL, 0);
    }

  return OK;
}

static int sf57_send(struct bt_driver_s *dev, enum bt_buf_type_e type,
                     void *data, size_t len)
{
  uint8_t *packet = (uint8_t *)data - 1; /* head_reserve */
  size_t offset = 0;
  int ret;
  unsigned int stalled = 0;

  switch (type)
    {
      case BT_CMD:     packet[0] = H4_COMMAND; break;
      case BT_ACL_OUT: packet[0] = H4_ACL; break;
      case BT_ISO_OUT: packet[0] = H4_ISO; break;
      default: return -EINVAL;
    }

  ret = nxmutex_lock(&g_txlock);
  if (ret < 0)
    {
      return ret;
    }

  while (offset < len + 1)
    {
      uint32_t wr;
      int used;
      size_t n;
      if (!g_active || g_fault)
        {
          ret = -EIO;
          break;
        }

      wr = TX_RING->wr;
      used = sf57_used(TX_RING->rd, wr);
      if (used < 0)
        {
          g_fault = true;
          ret = used;
          break;
        }

      UP_DMB();
      n = MIN(len + 1 - offset, MIN(RING_SIZE - used, RING_SIZE - (wr >> 16)));
      if (n == 0)
        {
          if (++stalled > 500)
            {
              /* A partial frame cannot be re-sent on the same stream. */
              g_fault = true;
              ret = -ETIMEDOUT;
              break;
            }

          nxsig_usleep(1000);
          continue;
        }

      memcpy(TX_RING->bytes + (wr >> 16), packet + offset, n);
      UP_DMB();
      TX_RING->wr = sf57_advance(wr, n);
      UP_DSB();
      putreg32(HCI_CHANNEL, HP_MAILBOX + MB_TRIGGER);
      offset += n;
      stalled = 0;
    }

  nxmutex_unlock(&g_txlock);
  return ret < 0 ? ret : (int)len;
}

static int sf57_open(struct bt_driver_s *dev)
{
  int ret = sf57_radio_prepare();
  if (ret < 0)
    {
      goto failed;
    }

  memset(TX_RING, 0, sizeof(*TX_RING));
  memset(RX_RING, 0, sizeof(*RX_RING));
  TX_RING->rd_addr = SF57_BT_TX_LP_ALIAS + 20;
  TX_RING->wr_addr = SF57_BT_TX_RING + 20;
  TX_RING->size = RING_SIZE;
  g_have = 0;
  g_discard = 0;
  g_fault = false;
  g_boot_event = true;
  putreg32(HCI_CHANNEL, LP_MAILBOX + MB_CLEAR);
  modifyreg32(HP_MAILBOX + MB_ENABLE, 0, HCI_CHANNEL);
  modifyreg32(LP_MAILBOX + MB_ENABLE, 0, HCI_CHANNEL);
  sf57_radio_release();
  for (unsigned int i = 0; i < 500; i++)
    {
      if (getreg16(SF57_BT_RX_RING + 16) == RING_SIZE)
        {
          g_active = true;
          up_enable_irq(SF57_LCPU2HCPU_IRQ);
          work_queue(LPWORK, &g_rxwork, sf57_receive, NULL, 0);
          return OK;
        }

      nxsig_usleep(1000);
    }

  syslog(LOG_ERR, "SF57 BT: ROM RX queue not ready (size=%d)\n",
         RX_RING->size);
  ret = -ETIMEDOUT;
failed:
  sf57_radio_stop();
  syslog(LOG_ERR, "SF57 BT: controller startup failed %d\n", ret);
  return ret;
}

static void sf57_close(struct bt_driver_s *dev)
{
  up_disable_irq(SF57_LCPU2HCPU_IRQ);
  g_active = false;
  work_cancel_sync(LPWORK, &g_rxwork);
  nxmutex_lock(&g_txlock);
  sf57_radio_stop();
  nxmutex_unlock(&g_txlock);
}

int sf57_bluetooth_register(void)
{
  int ret = irq_attach(SF57_LCPU2HCPU_IRQ, sf57_interrupt, NULL);
  if (ret >= 0)
    {
      ret = bt_driver_register(&g_bt);
      if (ret < 0)
        {
          irq_detach(SF57_LCPU2HCPU_IRQ);
        }
    }

  return ret;
}
