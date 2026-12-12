/* SPDX-License-Identifier: Apache-2.0 */

/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_usbdev.c
 *
 * SF32LB57x USB device controller (Mentor MUSB core) - NuttX usbdev lower
 * half.
 *
 * Hardware facts (vendor SDK):
 *   - USBC at 0x50047000, IRQ 92 (NuttX 16+92=108), full speed only.
 *   - MUSB common registers 0x00..0x7f, endpoint bank n at 0x100+0x10*n,
 *     FIFO n at 0x20+4*n.
 *   - D+ = PA35, D- = PA36; both pads must use the analog function.
 *   - Clock: HPSYS_CFG.ANAU_CR.EN_BG -> HPSYS_RCC.ENR2.USBC -> mode_48m = 3.
 *   - EP0 max packet fixed at 64; IN banks 1..3, OUT banks 1..2.
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/arch.h>
#include <nuttx/kmalloc.h>
#include <nuttx/irq.h>
#include <nuttx/spinlock.h>
#include <nuttx/usb/usb.h>
#include <nuttx/usb/usbdev.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#if defined(CONFIG_SF57_USBDEV) && defined(CONFIG_USBDEV)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF57_HPSYS_RCC_ENR2     (0x50000000u + 0x0cu)
#define SF57_HPSYS_CFG_ANAU_CR  (0x5000b000u + 0x44u)
#define SF57_HPSYS_CFG_USBCR    (0x5000b000u + 0x3cu)

#define SF57_RCC_ENR2_USBC      (1u << 6)
#define SF57_ANAU_CR_EN_BG      (1u << 0)
#define SF57_USBCR_USB_EN       (1u << 0)
#define SF57_USBCR_DM_PD        (1u << 5)
#define SF57_USBCR_DP_EN        (1u << 6)

#define SF57_USBC_BASE          0x50047000u
#define SF57_USBC_FADDR         (SF57_USBC_BASE + 0x00u)
#define SF57_USBC_POWER         (SF57_USBC_BASE + 0x01u)
#define SF57_USBC_INTRTX        (SF57_USBC_BASE + 0x02u)
#define SF57_USBC_INTRRX        (SF57_USBC_BASE + 0x04u)
#define SF57_USBC_INTRTXE       (SF57_USBC_BASE + 0x06u)
#define SF57_USBC_INTRRXE       (SF57_USBC_BASE + 0x08u)
#define SF57_USBC_INTRUSB       (SF57_USBC_BASE + 0x0au)
#define SF57_USBC_INTRUSBE      (SF57_USBC_BASE + 0x0bu)
#define SF57_USBC_FRAME         (SF57_USBC_BASE + 0x0cu)
#define SF57_USBC_INDEX         (SF57_USBC_BASE + 0x0eu)
#define SF57_USBC_DEVCTL        (SF57_USBC_BASE + 0x60u)
#define SF57_USBC_USBCFG        (SF57_USBC_BASE + 0x370u)
#define SF57_USBC_MODE_48M      (SF57_USBC_BASE + 0x3beu)
#define SF57_USBC_SOFT_RST      (SF57_USBC_BASE + 0x7fu)

#define SF57_EP_BANK(n)         (SF57_USBC_BASE + 0x100u + 0x10u * (n))
#define SF57_EP_TXMAXP(n)       (SF57_EP_BANK(n) + 0x00u)
#define SF57_EP_CSR(n)          (SF57_EP_BANK(n) + 0x02u)
#define SF57_EP_RXMAXP(n)       (SF57_EP_BANK(n) + 0x04u)
#define SF57_EP_RXCSR(n)        (SF57_EP_BANK(n) + 0x06u)
#define SF57_EP_RXCOUNT(n)      (SF57_EP_BANK(n) + 0x08u)
#define SF57_FIFO(n)            (SF57_USBC_BASE + 0x020u + 4u * (n))

#define USB_POWER_SOFTCONN      (1u << 6)
#define USB_POWER_HSENAB        (1u << 5)
#define USB_POWER_RESUME        (1u << 2)

#define USB_DEVCTL_SESSION      0x01

#define USB_INTR_SUSPEND        (1u << 0)
#define USB_INTR_RESUME         (1u << 1)
#define USB_INTR_RESET          (1u << 2)

#define USB_CSR0_RXPKTRDY       (1u << 0)
#define USB_CSR0_TXPKTRDY       (1u << 1)
#define USB_CSR0_P_SENTSTALL    (1u << 2)
#define USB_CSR0_P_DATAEND      (1u << 3)
#define USB_CSR0_P_SETUPEND     (1u << 4)
#define USB_CSR0_P_SENDSTALL    (1u << 5)
#define USB_CSR0_P_SVDRXPKTRDY  (1u << 6)
#define USB_CSR0_P_SVDSETUPEND  (1u << 7)
#define USB_CSR0_FLUSHFIFO      (1u << 8)

#define USB_TXCSR_TXPKTRDY      (1u << 0)
#define USB_TXCSR_FIFONOTEMPTY  (1u << 1)
#define USB_TXCSR_FLUSHFIFO     (1u << 3)
#define USB_TXCSR_P_SENDSTALL   (1u << 4)
#define USB_TXCSR_P_SENTSTALL   (1u << 5)
#define USB_TXCSR_CLRDATATOG    (1u << 6)
#define USB_TXCSR_MODE          (1u << 13)

#define USB_RXCSR_RXPKTRDY      (1u << 0)
#define USB_RXCSR_OVERRUN       (1u << 2)
#define USB_RXCSR_FLUSHFIFO     (1u << 4)
#define USB_RXCSR_P_SENDSTALL   (1u << 5)
#define USB_RXCSR_P_SENTSTALL   (1u << 6)
#define USB_RXCSR_CLRDATATOG    (1u << 7)
#define USB_RXCSR_DISNYET       (1u << 12)

#define USB_USBCFG_AVALID       (1u << 3)
#define USB_USBCFG_AVALID_DR    (1u << 2)

#define SF57_PIN_ANALOG         0x0fu
#define SF57_USB_DP_PAD         35
#define SF57_USB_DM_PAD         36

#define SF57_USB_IRQ            (16 + 92)

#define SF57_MAX_EPS            8
/* IN endpoints use slots 0..7, OUT endpoints use 8..15 */
#define SF57_EP_INDEX(in, n)    ((in) ? (n) : (SF57_MAX_EPS + (n)))
#define SF57_EP0_MAXPACKET      64
#define SF57_IN_EP_MAX          3
#define SF57_OUT_EP_MAX         2

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_usbdev_s;

enum sf57_ep0state_e
{
  SF57_EP0_IDLE = 0,
  SF57_EP0_DATA_IN,
  SF57_EP0_DATA_OUT,
  SF57_EP0_STATUS_IN,
  SF57_EP0_STATUS_OUT
};

struct sf57_req_s
{
  struct usbdev_req_s req;   /* Must be first */
  FAR struct sf57_req_s *flink;
  FAR struct usbdev_ep_s *ep;  /* Endpoint the request was submitted to */
};

struct sf57_ep_s
{
  struct usbdev_ep_s ep;     /* Must be first */
  FAR struct sf57_usbdev_s *dev;
  FAR struct sf57_req_s *head;
  FAR struct sf57_req_s *tail;
  FAR struct sf57_req_s *active;
  uint16_t maxpacket;
  uint8_t epphy;
  uint8_t eptype;
  bool in;
  bool used;
  bool stalled;
  bool disabled;
  bool zlp_pending;
  bool rx_waiting;
};

struct sf57_usbdev_s
{
  struct usbdev_s usbdev;    /* Must be first */
  FAR struct usbdevclass_driver_s *driver;
  struct sf57_ep_s eplist[SF57_MAX_EPS * 2];

  uint8_t devaddr;
  uint8_t pending_addr;
  bool addr_pending;
  bool selfpowered;
  bool connected;
  bool ep0_nostatus;

  enum sf57_ep0state_e ep0state;
  struct usb_ctrlreq_s ctrl;
  FAR struct sf57_req_s *ep0req;
  FAR const uint8_t *ep0ptr;
  uint16_t ep0len;
  uint16_t ep0sent;
  uint8_t ep0buf[SF57_EP0_MAXPACKET];
  uint16_t ep0datalen;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int  sf57_ep_configure(FAR struct usbdev_ep_s *ep,
                              FAR const struct usb_epdesc_s *desc,
                              bool last);
static int  sf57_ep_disable(FAR struct usbdev_ep_s *ep);
static FAR struct usbdev_req_s *sf57_ep_allocreq(FAR struct usbdev_ep_s *ep);
static void sf57_ep_freereq(FAR struct usbdev_ep_s *ep,
                            FAR struct usbdev_req_s *req);
static int  sf57_ep_submit(FAR struct usbdev_ep_s *ep,
                           FAR struct usbdev_req_s *req);
static int  sf57_ep_cancel(FAR struct usbdev_ep_s *ep,
                           FAR struct usbdev_req_s *req);
static int  sf57_ep_stall(FAR struct usbdev_ep_s *ep, bool resume);

static int sf57_usb_interrupt(int irq, FAR void *context, FAR void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct sf57_usbdev_s g_sf57_usbdev;

/* bring-up echo: mirror bulk-OUT payloads back on the bulk-IN endpoint */

static volatile int g_sf57_usb_echo = 1;

static volatile uint32_t g_sf57_usb_irq_count;
static volatile uint32_t g_su_log[32];
static volatile uint8_t  g_su_n;
static volatile int16_t  g_su_ret[32];
static volatile uint16_t g_su_tx[32];
static volatile uint16_t g_ep0_log[24];
static volatile uint8_t  g_ep0_st[24];
static volatile uint8_t  g_ep0_n;
static volatile uint32_t g_rx_events;
static volatile uint32_t g_rx_bytes;
static volatile uint32_t g_tx_events;
static volatile uint16_t g_rx_last;
static volatile uint8_t  g_rx_ep;
static volatile uint32_t g_sub_log[8];
static volatile uint32_t g_sf57_usb_reset_count;
static volatile uint32_t g_sf57_usb_setup_count;

static const struct usbdev_epops_s g_epops =
{
  .configure = sf57_ep_configure,
  .disable   = sf57_ep_disable,
  .allocreq  = sf57_ep_allocreq,
  .freereq   = sf57_ep_freereq,
  .submit    = sf57_ep_submit,
  .cancel    = sf57_ep_cancel,
  .stall     = sf57_ep_stall,
};

/****************************************************************************
 * Small helpers
 ****************************************************************************/

static void sf57_ep0_stall(void)
{
  putreg16(USB_CSR0_P_SENDSTALL, SF57_EP_CSR(0));
}

static void sf57_req_complete(FAR struct sf57_req_s *privreq, size_t xfrd,
                              int16_t result)
{
  if (privreq == NULL)
    {
      return;
    }

  privreq->req.xfrd = xfrd;
  privreq->req.result = result;

  if (privreq->req.callback != NULL)
    {
      privreq->req.callback(privreq->ep, &privreq->req);
    }
}

/* Enqueue/dequeue */

static void sf57_req_enqueue(FAR struct sf57_ep_s *privep,
                             FAR struct sf57_req_s *privreq)
{
  privreq->flink = NULL;

  if (privep->tail != NULL)
    {
      privep->tail->flink = privreq;
    }
  else
    {
      privep->head = privreq;
    }

  privep->tail = privreq;
}

static FAR struct sf57_req_s *sf57_req_dequeue(FAR struct sf57_ep_s *privep)
{
  FAR struct sf57_req_s *privreq = privep->head;

  if (privreq != NULL)
    {
      privep->head = privreq->flink;
      if (privep->head == NULL)
        {
          privep->tail = NULL;
        }

      privreq->flink = NULL;
    }

  return privreq;
}

/****************************************************************************
 * Endpoint data path
 ****************************************************************************/

static void sf57_txstart(FAR struct sf57_ep_s *privep)
{
  FAR struct sf57_req_s *privreq;
  uint16_t csr;
  size_t nbytes;

  if (privep->active != NULL)
    {
      return;
    }

  privreq = sf57_req_dequeue(privep);
  if (privreq == NULL)
    {
      return;
    }

  privep->active = privreq;
  privreq->req.xfrd = 0;
  privreq->req.result = -EINPROGRESS;

  csr = getreg16(SF57_EP_CSR(privep->epphy));
  if ((csr & USB_TXCSR_FIFONOTEMPTY) != 0)
    {
      putreg16(csr | USB_TXCSR_FLUSHFIFO, SF57_EP_CSR(privep->epphy));
      csr = getreg16(SF57_EP_CSR(privep->epphy));
    }

  nbytes = privreq->req.len;
  if (nbytes > privep->maxpacket)
    {
      nbytes = privep->maxpacket;
    }

  for (size_t i = 0; i < nbytes; i++)
    {
      putreg8(privreq->req.buf[i], SF57_FIFO(privep->epphy));
    }

  privreq->req.xfrd = nbytes;
  privep->zlp_pending = (privreq->req.flags & USBDEV_REQFLAGS_NULLPKT) &&
                         privreq->req.len != 0 &&
                         privreq->req.len % privep->maxpacket == 0;

  putreg16((csr & ~USB_TXCSR_P_SENTSTALL) | USB_TXCSR_MODE |
           USB_TXCSR_TXPKTRDY, SF57_EP_CSR(privep->epphy));
}

static void sf57_txdone(FAR struct sf57_ep_s *privep)
{
  FAR struct sf57_req_s *privreq = privep->active;
  size_t total;
  size_t sent;
  size_t remaining;
  uint16_t csr;

  if (privreq == NULL)
    {
      return;
    }

  g_tx_events++;
  total = privreq->req.len;
  sent  = privreq->req.xfrd;

  if (sent >= total)
    {
      /* Complete the request only after the optional ZLP is acknowledged.
       * The completion callback can reuse or free the request immediately.
       */
      if (privep->zlp_pending)
        {
          privep->zlp_pending = false;
          csr = getreg16(SF57_EP_CSR(privep->epphy));
          putreg16((csr & ~USB_TXCSR_P_SENTSTALL) | USB_TXCSR_MODE |
                   USB_TXCSR_TXPKTRDY, SF57_EP_CSR(privep->epphy));
          return;
        }

      privep->active = NULL;
      sf57_req_complete(privreq, total, OK);
      sf57_txstart(privep);
      return;
    }

  remaining = total - sent;
  if (remaining > privep->maxpacket)
    {
      remaining = privep->maxpacket;
    }

  for (size_t i = 0; i < remaining; i++)
    {
      putreg8(privreq->req.buf[sent + i], SF57_FIFO(privep->epphy));
    }

  privreq->req.xfrd += remaining;

  csr = getreg16(SF57_EP_CSR(privep->epphy));
  putreg16((csr & ~USB_TXCSR_P_SENTSTALL) | USB_TXCSR_MODE |
           USB_TXCSR_TXPKTRDY, SF57_EP_CSR(privep->epphy));
}

static void sf57_rxready(FAR struct sf57_ep_s *privep)
{
  FAR struct sf57_req_s *privreq;
  uint16_t csr;
  uint16_t count;
  size_t room;
  size_t nbytes;

  csr = getreg16(SF57_EP_RXCSR(privep->epphy));

  if ((csr & USB_RXCSR_RXPKTRDY) == 0)
    {
      return;
    }

  privreq = privep->active;
  if (privreq == NULL)
    {
      /* Keep RXPKTRDY set. The core then backpressures the host until a
       * buffer arrives. Resume from interrupt context, never from submit.
       */
      privep->rx_waiting = true;
      modifyreg16(SF57_USBC_INTRRXE, 1u << privep->epphy, 0);
      return;
    }

  privep->rx_waiting = false;
  count = getreg16(SF57_EP_RXCOUNT(privep->epphy));
  g_rx_events++;
  g_rx_bytes += count;
  g_rx_last = count;
  g_rx_ep = privep->epphy;

  room = privreq->req.len - privreq->req.xfrd;
  nbytes = count;
  if (nbytes > room)
    {
      nbytes = room;
    }

  for (size_t i = 0; i < nbytes; i++)
    {
      privreq->req.buf[privreq->req.xfrd + i] = getreg8(SF57_FIFO(privep->epphy));
    }

  /* Drain anything we could not store */

  for (size_t i = nbytes; i < count; i++)
    {
      (void)getreg8(SF57_FIFO(privep->epphy));
    }

  privreq->req.xfrd += nbytes;

  putreg16(csr & ~USB_RXCSR_RXPKTRDY, SF57_EP_RXCSR(privep->epphy));


  if (count < privep->maxpacket || privreq->req.xfrd >= privreq->req.len)
    {
      privep->active = NULL;
      sf57_req_complete(privreq, privreq->req.xfrd,
                        count > room ? -EOVERFLOW : OK);

      /* Arm the next queued request, if any. */

      if (privep->active == NULL && privep->head != NULL)
        {
          privep->active = sf57_req_dequeue(privep);
        }
    }
}

static void sf57_ep0_apply_address(FAR struct sf57_usbdev_s *priv)
{
  if (priv->addr_pending)
    {
      priv->devaddr = priv->pending_addr;
      putreg8(priv->devaddr, SF57_USBC_FADDR);
      priv->addr_pending = false;
    }
}

/* Finish the current EP0 transfer: publish the pending address and invoke the
 * request completion callback once.
 */

static void sf57_ep0_complete(FAR struct sf57_usbdev_s *priv)
{
  FAR struct sf57_req_s *privreq = priv->ep0req;

  priv->ep0req = NULL;

  if (privreq != NULL)
    {
      sf57_req_complete(privreq, privreq->req.len, OK);
    }
}

/* Send an empty IN packet to terminate the control transfer (status stage). */

static void sf57_ep0_status_in(FAR struct sf57_usbdev_s *priv)
{
  putreg16(USB_CSR0_TXPKTRDY | USB_CSR0_P_DATAEND, SF57_EP_CSR(0));
  priv->ep0state = SF57_EP0_STATUS_IN;
}

/* Push the next chunk of the current EP0 IN response. */

static void sf57_ep0_send_chunk(FAR struct sf57_usbdev_s *priv)
{
  FAR const uint8_t *buf = priv->ep0ptr;
  size_t nbytes = priv->ep0len - priv->ep0sent;

  if (nbytes > SF57_EP0_MAXPACKET)
    {
      nbytes = SF57_EP0_MAXPACKET;
    }

  if (buf != NULL)
    {
      size_t i;

      for (i = 0; i < nbytes; i++)
        {
          putreg8(buf[priv->ep0sent + i], SF57_FIFO(0));
        }
    }

  priv->ep0sent += nbytes;
  priv->ep0state = SF57_EP0_DATA_IN;

  putreg16(USB_CSR0_TXPKTRDY |
           (priv->ep0sent >= priv->ep0len ? USB_CSR0_P_DATAEND : 0),
           SF57_EP_CSR(0));
}

static void sf57_ep0_dispatch(FAR struct sf57_usbdev_s *priv,
                              FAR uint8_t *dataout, uint16_t outlen)
{
  FAR struct usbdevclass_driver_s *driver = priv->driver;
  int ret;

  if (driver == NULL)
    {
      sf57_ep0_stall();
      priv->ep0state = SF57_EP0_IDLE;
      return;
    }

  ret = CLASS_SETUP(driver, &priv->usbdev, &priv->ctrl, dataout, outlen);
  if (g_su_n > 0)
    {
      g_su_ret[g_su_n - 1] = (int16_t)ret;
    }

  if (ret < 0)
    {
      sf57_ep0_stall();
      priv->ep0state = SF57_EP0_IDLE;
      return;
    }

  /* If the class driver did not submit a response, terminate the transfer
   * ourselves (zero length status for OUT/no-data requests, stall for an IN
   * request that produced nothing).
   */

  if (priv->ep0req == NULL && priv->ep0state == SF57_EP0_IDLE)
    {
      sf57_ep0_status_in(priv);
    }
}

static void sf57_ep0_setup(FAR struct sf57_usbdev_s *priv)
{
  size_t wlen = (size_t)priv->ctrl.len[0] |
                ((size_t)priv->ctrl.len[1] << 8);
  bool in = (priv->ctrl.type & USB_REQ_DIR_IN) != 0;
  uint16_t value = (uint16_t)priv->ctrl.value[0] |
                   ((uint16_t)priv->ctrl.value[1] << 8);
  uint8_t type = priv->ctrl.type;
  uint16_t ack;
  bool local = false;

  priv->ep0datalen = 0;

  if (g_su_n < 32)
    {
      g_su_log[g_su_n] = ((uint32_t)type << 24) |
                         ((uint32_t)priv->ctrl.req << 16) | value;
      g_su_ret[g_su_n] = 999;
      g_su_tx[g_su_n]  = 0;
      g_su_n++;
    }

  /* Clear SETUPEND before acknowledging (vendor sequence). */

  putreg16(USB_CSR0_P_SETUPEND, SF57_EP_CSR(0));
  while ((getreg16(SF57_EP_CSR(0)) & USB_CSR0_P_SETUPEND) != 0)
    {
    }

  if (wlen == 0)
    {
      /* No data stage: evaluate standard requests locally, otherwise let the
       * class driver run with its status reply suppressed.
       */

      if ((type & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_STANDARD)
        {
          switch (priv->ctrl.req)
            {
              case USB_REQ_SETADDRESS:
                priv->pending_addr = value & 0x7f;
                priv->addr_pending = true;
                local = true;
                break;

              case USB_REQ_CLEARFEATURE:
              case USB_REQ_SETFEATURE:
                local = true;
                break;

              default:
                break;
            }
        }

      if (!local && priv->driver != NULL)
        {
          int ret;

          priv->ep0_nostatus = true;
          ret = CLASS_SETUP(priv->driver, &priv->usbdev, &priv->ctrl,
                            NULL, 0);
          priv->ep0_nostatus = false;

          if (g_su_n > 0)
            {
              g_su_ret[g_su_n - 1] = (int16_t)ret;
            }

          if (ret < 0)
            {
              putreg16(USB_CSR0_P_SVDRXPKTRDY | USB_CSR0_FLUSHFIFO |
                       USB_CSR0_P_SENDSTALL, SF57_EP_CSR(0));
              priv->ep0state = SF57_EP0_IDLE;
              return;
            }
        }

      ack = USB_CSR0_P_SVDRXPKTRDY | USB_CSR0_FLUSHFIFO |
            USB_CSR0_P_DATAEND;
      if (in)
        {
          ack |= USB_CSR0_TXPKTRDY;
        }

      putreg16(ack, SF57_EP_CSR(0));
      priv->ep0state = SF57_EP0_IDLE;

      /* deferred address apply: FADDR is written once the status stage has
       * completed (see the interrupt entry below).
       */

      return;
    }

  /* Data stage present: acknowledge the SETUP, then run the data phase. */

  putreg16(USB_CSR0_P_SVDRXPKTRDY | USB_CSR0_FLUSHFIFO, SF57_EP_CSR(0));
  while ((getreg16(SF57_EP_CSR(0)) & USB_CSR0_RXPKTRDY) != 0)
    {
    }

  if (in)
    {
      priv->ep0state = SF57_EP0_DATA_IN;
      sf57_ep0_dispatch(priv, NULL, 0);
    }
  else
    {
      priv->ep0state = SF57_EP0_DATA_OUT;
    }
}

static void sf57_ep0_interrupt(FAR struct sf57_usbdev_s *priv)
{
  uint16_t csr = getreg16(SF57_EP_CSR(0));
  uint16_t count = getreg16(SF57_EP_RXCOUNT(0));

  if (g_ep0_n < 24)
    {
      g_ep0_st[g_ep0_n]  = (uint8_t)priv->ep0state;
      g_ep0_log[g_ep0_n] = csr;
      g_ep0_n++;
    }

  if ((csr & USB_CSR0_P_SENTSTALL) != 0)
    {
      putreg16(csr & ~USB_CSR0_P_SENTSTALL, SF57_EP_CSR(0));
      csr = getreg16(SF57_EP_CSR(0));
    }

  /* Apply a pending SET_ADDRESS once the status stage is over (EP0 idle and
   * no packet in flight).
   */

  if (priv->addr_pending && priv->ep0state == SF57_EP0_IDLE &&
      (csr & (USB_CSR0_RXPKTRDY | USB_CSR0_TXPKTRDY)) == 0)
    {
      sf57_ep0_apply_address(priv);
    }

  switch (priv->ep0state)
    {
      case SF57_EP0_DATA_IN:
        {
          if ((csr & USB_CSR0_TXPKTRDY) == 0)
            {
              if (priv->ep0sent >= priv->ep0len)
                {
                  if (g_su_n > 0)
                    {
                      g_su_tx[g_su_n - 1] = (uint16_t)priv->ep0len;
                    }

                  sf57_ep0_complete(priv);
                  priv->ep0state = SF57_EP0_STATUS_OUT;
                }
              else
                {
                  sf57_ep0_send_chunk(priv);
                }
            }
        }
        break;

      case SF57_EP0_DATA_OUT:
        {
          if ((csr & USB_CSR0_RXPKTRDY) != 0)
            {
              size_t room = sizeof(priv->ep0buf) - priv->ep0datalen;
              size_t nbytes = count;

              if (nbytes > room)
                {
                  nbytes = room;
                }

              for (size_t i = 0; i < nbytes; i++)
                {
                  priv->ep0buf[priv->ep0datalen + i] = getreg8(SF57_FIFO(0));
                }

              for (size_t i = nbytes; i < count; i++)
                {
                  (void)getreg8(SF57_FIFO(0));
                }

              priv->ep0datalen += nbytes;

              if (count < SF57_EP0_MAXPACKET ||
                  priv->ep0datalen >= priv->ep0len)
                {
                  putreg16(USB_CSR0_P_SVDRXPKTRDY | USB_CSR0_P_DATAEND,
                           SF57_EP_CSR(0));
                  priv->ep0state = SF57_EP0_IDLE;
                  sf57_ep0_dispatch(priv, priv->ep0buf, priv->ep0datalen);
                }
              else
                {
                  putreg16(USB_CSR0_P_SVDRXPKTRDY, SF57_EP_CSR(0));
                }
            }
        }
        break;

      case SF57_EP0_STATUS_OUT:
        {
          if ((csr & USB_CSR0_RXPKTRDY) != 0)
            {
              for (uint16_t i = 0; i < count; i++)
                {
                  (void)getreg8(SF57_FIFO(0));
                }

              putreg16(USB_CSR0_P_SVDRXPKTRDY | USB_CSR0_P_DATAEND,
                       SF57_EP_CSR(0));
            }

          priv->ep0state = SF57_EP0_IDLE;
        }
        break;

      default:                      /* IDLE: expect a SETUP packet */
        {
          if ((csr & USB_CSR0_RXPKTRDY) != 0 && count >= 8)
            {
              for (size_t i = 0; i < 8; i++)
                {
                  ((uint8_t *)&priv->ctrl)[i] = getreg8(SF57_FIFO(0));
                }

              for (uint16_t i = 8; i < count; i++)
                {
                  (void)getreg8(SF57_FIFO(0));
                }

              g_sf57_usb_setup_count++;
              sf57_ep0_setup(priv);
            }
        }
        break;
    }
}

static int sf57_ep0_submit(FAR struct sf57_usbdev_s *priv,
                           FAR struct usbdev_req_s *req)
{
  FAR struct sf57_req_s *privreq = (FAR struct sf57_req_s *)req;

  /* A zero-length control reply means the status stage was already completed
   * together with the SETUP acknowledge: just tell the class driver.
   */

  if (priv->ep0_nostatus || req->len == 0)
    {
      req->xfrd   = 0;
      req->result = OK;
      if (req->callback != NULL)
        {
          req->callback(&priv->eplist[0].ep, req);
        }

      return OK;
    }

  privreq->ep   = &priv->eplist[0].ep;
  priv->ep0req  = privreq;
  priv->ep0ptr  = req->buf;
  priv->ep0len  = req->len;
  priv->ep0sent = 0;
  req->xfrd     = 0;
  req->result   = -EINPROGRESS;

  sf57_ep0_send_chunk(priv);
  return OK;
}

/****************************************************************************
 * Endpoint operations
 ****************************************************************************/

static int sf57_ep_configure(FAR struct usbdev_ep_s *ep,
                             FAR const struct usb_epdesc_s *desc, bool last)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;
  uint16_t maxpacket = (uint16_t)desc->mxpacketsize[0] |
                       ((uint16_t)desc->mxpacketsize[1] << 8);

  if (privep->epphy == 0)
    {
      return OK;
    }

  if (maxpacket == 0) return -EINVAL;
  privep->disabled = false;
  privep->maxpacket = maxpacket;
  ep->maxpacket = maxpacket;

  if (privep->in)
    {
      putreg16(USB_TXCSR_MODE | USB_TXCSR_CLRDATATOG, SF57_EP_CSR(privep->epphy));
      putreg16(maxpacket, SF57_EP_TXMAXP(privep->epphy));
      modifyreg16(SF57_USBC_INTRTXE, 0, 1u << privep->epphy);
    }
  else
    {
      putreg16(maxpacket, SF57_EP_RXMAXP(privep->epphy));

      /* Start from a clean RXCSR: no stale RXPKTRDY/OERR/STALL bits, then
       * flush the FIFO and clear the data toggle.
       */

      /* PIO / bulk / manual RXPKTRDY clear: only the high byte is touched so a
       * packet that is already pending stays intact.
       */

      putreg8(0, SF57_EP_RXCSR(privep->epphy) + 1);

      /* FLUSHFIFO is only valid while RXPKTRDY is set (chip SVD); otherwise a
       * flush can corrupt the endpoint state.
       */

      if ((getreg8(SF57_EP_RXCSR(privep->epphy)) & 0x01u) != 0)
        {
          putreg8(USB_RXCSR_CLRDATATOG | USB_RXCSR_FLUSHFIFO,
                  SF57_EP_RXCSR(privep->epphy));
        }
      else
        {
          putreg8(USB_RXCSR_CLRDATATOG, SF57_EP_RXCSR(privep->epphy));
        }

      /* bank as OUT: clear TXCSR.MODE so the core listens on the OUT side. */

      modifyreg16(SF57_EP_CSR(privep->epphy), USB_TXCSR_MODE, 0);

      modifyreg16(SF57_USBC_INTRRXE, 0, 1u << privep->epphy);
    }

  return OK;
}

static int sf57_ep_disable(FAR struct usbdev_ep_s *ep)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;
  FAR struct sf57_req_s *privreq;

  if (privep->epphy == 0)
    {
      return OK;
    }

  irqstate_t flags = enter_critical_section();
  privep->disabled = true;
  privep->rx_waiting = false;
  privep->zlp_pending = false;
  if (privep->in)
    {
      modifyreg16(SF57_USBC_INTRTXE, 1u << privep->epphy, 0);
      putreg16(USB_TXCSR_FLUSHFIFO, SF57_EP_CSR(privep->epphy));
    }
  else
    {
      modifyreg16(SF57_USBC_INTRRXE, 1u << privep->epphy, 0);
      if (getreg16(SF57_EP_RXCSR(privep->epphy)) & USB_RXCSR_RXPKTRDY)
        {
          putreg16(USB_RXCSR_FLUSHFIFO, SF57_EP_RXCSR(privep->epphy));
        }
    }

  while ((privreq = sf57_req_dequeue(privep)) != NULL)
    {
      sf57_req_complete(privreq, 0, -ESHUTDOWN);
    }

  if (privep->active != NULL)
    {
      privreq = privep->active;
      privep->active = NULL;
      sf57_req_complete(privreq, privreq->req.xfrd, -ESHUTDOWN);
    }

  leave_critical_section(flags);
  return OK;
}

static FAR struct usbdev_req_s *sf57_ep_allocreq(FAR struct usbdev_ep_s *ep)
{
  FAR struct sf57_req_s *privreq;

  privreq = (FAR struct sf57_req_s *)kmm_zalloc(sizeof(struct sf57_req_s));
  if (privreq == NULL)
    {
      return NULL;
    }

  return &privreq->req;
}

static void sf57_ep_freereq(FAR struct usbdev_ep_s *ep,
                            FAR struct usbdev_req_s *req)
{
  if (req != NULL)
    {
      kmm_free(req);
    }
}

static int sf57_ep_submit(FAR struct usbdev_ep_s *ep,
                          FAR struct usbdev_req_s *req)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;
  FAR struct sf57_usbdev_s *priv = privep->dev;
  FAR struct sf57_req_s *privreq = (FAR struct sf57_req_s *)req;

  if (privep->epphy == 0)
    {
      return sf57_ep0_submit(priv, req);
    }

  irqstate_t flags = enter_critical_section();
  if (privep->disabled || privep->maxpacket == 0)
    {
      leave_critical_section(flags);
      return -ESHUTDOWN;
    }

  req->xfrd = 0;
  req->result = -EINPROGRESS;

  privreq->ep = ep;
  g_sub_log[privep->epphy | (privep->in ? 0x04 : 0x00)]++;

  sf57_req_enqueue(privep, privreq);

  if (privep->in)
    {
      sf57_txstart(privep);
    }
  else if (privep->active == NULL)
    {
      privep->active = sf57_req_dequeue(privep);
      if (privep->rx_waiting)
        {
          modifyreg16(SF57_USBC_INTRRXE, 0, 1u << privep->epphy);
          up_trigger_irq(SF57_USB_IRQ, 0);
        }
    }

  leave_critical_section(flags);
  return OK;
}

static int sf57_ep_cancel(FAR struct usbdev_ep_s *ep,
                          FAR struct usbdev_req_s *req)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;
  FAR struct sf57_req_s *privreq = (FAR struct sf57_req_s *)req;
  FAR struct sf57_req_s *curr;
  FAR struct sf57_req_s *prev = NULL;

  if (req == NULL) return -EINVAL;

  irqstate_t flags = enter_critical_section();
  if (privep->active == privreq)
    {
      privep->active = NULL;
      if (privep->in)
        {
          uint16_t csr = getreg16(SF57_EP_CSR(privep->epphy));
          privep->zlp_pending = false;
          if (csr & (USB_TXCSR_FIFONOTEMPTY | USB_TXCSR_TXPKTRDY))
            {
              putreg16(USB_TXCSR_MODE | USB_TXCSR_FLUSHFIFO,
                       SF57_EP_CSR(privep->epphy));
            }

          putreg16(1u << privep->epphy, SF57_USBC_INTRTX);
        }

      sf57_req_complete(privreq, privreq->req.xfrd, -ESHUTDOWN);
      /* Callbacks may have rearmed or disabled this endpoint. */
      if (!privep->disabled && privep->active == NULL)
        {
          if (privep->in) sf57_txstart(privep);
          else privep->active = sf57_req_dequeue(privep);
        }

      leave_critical_section(flags);
      return OK;
    }

  for (curr = privep->head; curr != NULL; prev = curr, curr = curr->flink)
    {
      if (curr == privreq)
        {
          if (prev == NULL)
            {
              privep->head = curr->flink;
            }
          else
            {
              prev->flink = curr->flink;
            }

          if (privep->tail == curr)
            {
              privep->tail = prev;
            }

          curr->flink = NULL;
          sf57_req_complete(privreq, 0, -ESHUTDOWN);
          leave_critical_section(flags);
          return OK;
        }
    }

  leave_critical_section(flags);
  return -EINVAL;
}

static int sf57_ep_stall(FAR struct usbdev_ep_s *ep, bool resume)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;
  uint16_t csr;

  if (privep->epphy == 0)
    {
      if (resume)
        {
          csr = getreg16(SF57_EP_CSR(0));
          putreg16(csr & ~USB_CSR0_P_SENTSTALL, SF57_EP_CSR(0));
        }
      else
        {
          putreg16(USB_CSR0_P_SENDSTALL, SF57_EP_CSR(0));
        }

      return OK;
    }

  if (privep->in)
    {
      csr = getreg16(SF57_EP_CSR(privep->epphy));
      if (resume)
        {
          csr &= ~(USB_TXCSR_P_SENDSTALL | USB_TXCSR_P_SENTSTALL);
          csr |= USB_TXCSR_CLRDATATOG;
        }
      else
        {
          csr |= USB_TXCSR_P_SENDSTALL;
        }

      putreg16(csr, SF57_EP_CSR(privep->epphy));
    }
  else
    {
      csr = getreg16(SF57_EP_RXCSR(privep->epphy));
      if (resume)
        {
          csr &= ~(USB_RXCSR_P_SENDSTALL | USB_RXCSR_P_SENTSTALL);
          csr |= USB_RXCSR_CLRDATATOG;
        }
      else
        {
          csr |= USB_RXCSR_P_SENDSTALL;
        }

      putreg16(csr, SF57_EP_RXCSR(privep->epphy));
    }

  return OK;
}

/****************************************************************************
 * Interrupt handler
 ****************************************************************************/

static int sf57_usb_interrupt(int irq, FAR void *context, FAR void *arg)
{
  FAR struct sf57_usbdev_s *priv = &g_sf57_usbdev;
  uint8_t intrusb;
  uint16_t tx;
  uint16_t rx;

  g_sf57_usb_irq_count++;

  intrusb = getreg8(SF57_USBC_INTRUSB);
  if (intrusb != 0)
    {
      putreg8(intrusb, SF57_USBC_INTRUSB);       /* W1C */

      if ((intrusb & USB_INTR_RESET) != 0)
        {
          g_sf57_usb_reset_count++;
          FAR struct sf57_req_s *ep0 = priv->ep0req;
          priv->ep0req = NULL;
          priv->ep0ptr = NULL;
          priv->ep0len = 0;
          priv->ep0sent = 0;
          priv->ep0_nostatus = false;
          if (priv->driver != NULL)
            {
              CLASS_DISCONNECT(priv->driver, &priv->usbdev);
            }

          for (int i = 1; i < SF57_MAX_EPS * 2; i++)
            {
              FAR struct sf57_ep_s *ep = &priv->eplist[i];
              if (ep->used && ep->epphy && !ep->disabled)
                {
                  sf57_ep_disable(&ep->ep);
                }
            }

          if (ep0 != NULL)
            {
              sf57_req_complete(ep0, ep0->req.xfrd, -ESHUTDOWN);
            }

          /* Discard stale endpoint IRQs before accepting the new setup. */
          putreg16(getreg16(SF57_USBC_INTRTX), SF57_USBC_INTRTX);
          putreg16(getreg16(SF57_USBC_INTRRX), SF57_USBC_INTRRX);
          putreg16(1, SF57_USBC_INTRTXE);
          putreg16(0, SF57_USBC_INTRRXE);
          priv->devaddr      = 0;
          priv->addr_pending = false;
          priv->ep0state     = SF57_EP0_IDLE;
          priv->ep0datalen   = 0;
          putreg8(0, SF57_USBC_FADDR);
          putreg16(USB_CSR0_P_SVDSETUPEND | USB_CSR0_P_SVDRXPKTRDY |
                   USB_CSR0_FLUSHFIFO, SF57_EP_CSR(0));
        }
    }

  tx = getreg16(SF57_USBC_INTRTX);
  rx = getreg16(SF57_USBC_INTRRX);

  if ((tx & 0x0001) != 0)
    {
      putreg16(0x0001, SF57_USBC_INTRTX);
      sf57_ep0_interrupt(priv);
    }

  for (int n = 1; n < SF57_MAX_EPS; n++)
    {
      if ((tx & (1u << n)) != 0)
        {
          putreg16(1u << n, SF57_USBC_INTRTX);
          sf57_txdone(&priv->eplist[SF57_EP_INDEX(true, n)]);
        }

      FAR struct sf57_ep_s *out = &priv->eplist[SF57_EP_INDEX(false, n)];
      if ((rx & (1u << n)) != 0 || (out->rx_waiting && out->active))
        {
          putreg16(1u << n, SF57_USBC_INTRRX);
          if (!out->disabled) sf57_rxready(out);
        }
    }

  return OK;
}

/****************************************************************************
 * Device operations
 ****************************************************************************/

static FAR struct usbdev_ep_s *
sf57_allocep(FAR struct usbdev_s *dev, uint8_t epphy, bool in, uint8_t eptype)
{
  FAR struct sf57_usbdev_s *priv = (FAR struct sf57_usbdev_s *)dev;
  FAR struct sf57_ep_s *privep = NULL;
  uint8_t maxep = in ? SF57_IN_EP_MAX : SF57_OUT_EP_MAX;
  uint8_t i;

  /* The class driver passes the endpoint address with the direction
   * bit set (for example 0x81); the bank number is the low 7 bits and
   * the direction is also given by the in argument.
   */

  epphy &= ~0x80u;

  (void)eptype;

  if (epphy != 0)
    {
      if (epphy > maxep || priv->eplist[SF57_EP_INDEX(in, epphy)].used)
        {
          return NULL;
        }

      privep = &priv->eplist[SF57_EP_INDEX(in, epphy)];
    }
  else
    {
      for (i = 1; i <= maxep; i++)
        {
          if (!priv->eplist[SF57_EP_INDEX(in, i)].used)
            {
              privep = &priv->eplist[SF57_EP_INDEX(in, i)];
              epphy = i;
              break;
            }
        }

      if (privep == NULL)
        {
          return NULL;
        }
    }

  privep->dev      = priv;
  privep->epphy    = epphy;
  privep->in       = in;
  privep->used     = true;
  privep->stalled  = false;
  privep->disabled = true;
  privep->rx_waiting = false;
  privep->zlp_pending = false;
  privep->head     = NULL;
  privep->tail     = NULL;
  privep->active   = NULL;
  privep->maxpacket = 64;

  privep->ep.ops       = &g_epops;
  privep->ep.eplog     = (in ? 0x80 : 0x00) | epphy;
  privep->ep.maxpacket = 64;
  privep->ep.fs        = dev;
  privep->ep.priv      = NULL;

  return &privep->ep;
}

static void sf57_freeep(FAR struct usbdev_s *dev, FAR struct usbdev_ep_s *ep)
{
  FAR struct sf57_ep_s *privep = (FAR struct sf57_ep_s *)ep;

  if (privep != NULL && privep->epphy != 0)
    {
      privep->used = false;
    }
}

static int sf57_getframe(FAR struct usbdev_s *dev)
{
  return (int)(getreg16(SF57_USBC_FRAME) & 0x7ff);
}

static int sf57_wakeup(FAR struct usbdev_s *dev)
{
  putreg8(getreg8(SF57_USBC_POWER) | USB_POWER_RESUME, SF57_USBC_POWER);
  up_udelay(5000);
  putreg8(getreg8(SF57_USBC_POWER) & ~USB_POWER_RESUME, SF57_USBC_POWER);
  return OK;
}

static int sf57_selfpowered(FAR struct usbdev_s *dev, bool selfpowered)
{
  FAR struct sf57_usbdev_s *priv = (FAR struct sf57_usbdev_s *)dev;

  priv->selfpowered = selfpowered;
  return OK;
}

static int sf57_pullup(FAR struct usbdev_s *dev, bool enable)
{
  uint8_t power = getreg8(SF57_USBC_POWER);

  if (enable)
    {
      power |= USB_POWER_SOFTCONN;
    }
  else
    {
      power &= ~USB_POWER_SOFTCONN;
    }

  putreg8(power, SF57_USBC_POWER);
  return OK;
}

static int sf57_ioctl(FAR struct usbdev_s *dev, unsigned code,
                      unsigned long param)
{
  return -ENOTTY;
}

static const struct usbdev_ops_s g_devops =
{
  .allocep     = sf57_allocep,
  .freeep      = sf57_freeep,
  .getframe    = sf57_getframe,
  .wakeup      = sf57_wakeup,
  .selfpowered = sf57_selfpowered,
  .pullup      = sf57_pullup,
  .ioctl       = sf57_ioctl,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void arm_usbinitialize(void)
{
  FAR struct sf57_usbdev_s *priv = &g_sf57_usbdev;
  uint32_t regval;
  int ret;

  memset(priv, 0, sizeof(*priv));

  priv->usbdev.ops       = &g_devops;
  priv->usbdev.dualspeed = 0;
  priv->usbdev.speed     = USB_SPEED_FULL;

  priv->eplist[0].dev       = priv;
  priv->eplist[0].epphy     = 0;
  priv->eplist[0].in        = true;
  priv->eplist[0].used      = true;
  priv->eplist[0].maxpacket = SF57_EP0_MAXPACKET;
  priv->eplist[0].ep.ops    = &g_epops;
  priv->eplist[0].ep.eplog  = 0;
  priv->eplist[0].ep.maxpacket = SF57_EP0_MAXPACKET;
  priv->eplist[0].ep.fs     = &priv->usbdev;
  priv->usbdev.ep0          = &priv->eplist[0].ep;

  priv->ep0state = SF57_EP0_IDLE;

  /* Bandgap, clock, pads, 48 MHz PHY clock, PHY enable. */

  regval = getreg32(SF57_HPSYS_CFG_ANAU_CR);
  if ((regval & SF57_ANAU_CR_EN_BG) == 0)
    {
      putreg32(regval | SF57_ANAU_CR_EN_BG, SF57_HPSYS_CFG_ANAU_CR);
    }

  modifyreg32(SF57_HPSYS_RCC_ENR2, 0, SF57_RCC_ENR2_USBC);
  up_udelay(10);

  putreg32(SF57_PIN_ANALOG, SF57_PIN_PA(SF57_USB_DP_PAD));
  putreg32(SF57_PIN_ANALOG, SF57_PIN_PA(SF57_USB_DM_PAD));

  putreg8(3, SF57_USBC_MODE_48M);

  modifyreg32(SF57_HPSYS_CFG_USBCR, 0,
              SF57_USBCR_USB_EN | SF57_USBCR_DM_PD | SF57_USBCR_DP_EN);

  putreg8(getreg8(SF57_USBC_USBCFG) |
          USB_USBCFG_AVALID | USB_USBCFG_AVALID_DR, SF57_USBC_USBCFG);
  putreg8(0xfe, SF57_USBC_BASE + 0x340u);
  putreg8(0xfe, SF57_USBC_BASE + 0x342u);

  /* Core reset into device mode. */

  putreg8(0, SF57_USBC_INTRUSBE);
  putreg16(0, SF57_USBC_INTRTXE);
  putreg16(0, SF57_USBC_INTRRXE);

  /* sf57_usb_soft_rst_removed: the vendor ROM and CherryUSB port never write
   * SOFT_RST; this core does not document a self-clearing soft reset, so
   * issuing one can leave the controller held in reset (no D+ pull-up, no
   * bus events).  Start from the state the boot ROM left instead.
   */

  putreg16(0, SF57_USBC_INTRTX);
  putreg16(0, SF57_USBC_INTRRX);
  putreg8(0, SF57_USBC_INTRUSB);
  putreg8(0, SF57_USBC_POWER);
  putreg8(0, SF57_USBC_FADDR);
  putreg8(0, SF57_USBC_INDEX);
  putreg8(USB_DEVCTL_SESSION, SF57_USBC_DEVCTL);

  putreg16(USB_CSR0_P_SVDSETUPEND | USB_CSR0_P_SVDRXPKTRDY |
           USB_CSR0_FLUSHFIFO, SF57_EP_CSR(0));

  putreg8(USB_INTR_RESET | USB_INTR_SUSPEND | USB_INTR_RESUME,
          SF57_USBC_INTRUSBE);
  putreg16(0x0001, SF57_USBC_INTRTXE);
  putreg16(0x0000, SF57_USBC_INTRRXE);

  ret = irq_attach(SF57_USB_IRQ, sf57_usb_interrupt, NULL);
  if (ret < 0)
    {
      uerr("ERROR: irq_attach(%d) failed: %d\n", SF57_USB_IRQ, ret);
      return;
    }

  up_enable_irq(SF57_USB_IRQ);

  _info("SF57 USB: usbdev ready, devctl=%02x\n", getreg8(SF57_USBC_DEVCTL));
}

void arm_usbuninitialize(void)
{
  putreg8(getreg8(SF57_USBC_POWER) & ~USB_POWER_SOFTCONN, SF57_USBC_POWER);
  putreg8(0, SF57_USBC_INTRUSBE);
  putreg16(0, SF57_USBC_INTRTXE);
  putreg16(0, SF57_USBC_INTRRXE);
  up_disable_irq(SF57_USB_IRQ);
  irq_detach(SF57_USB_IRQ);
}





int usbdev_register(FAR struct usbdevclass_driver_s *driver)
{
  FAR struct sf57_usbdev_s *priv = &g_sf57_usbdev;
  int ret;

  if (driver == NULL || driver->ops == NULL || driver->ops->bind == NULL ||
      driver->ops->unbind == NULL || driver->ops->disconnect == NULL ||
      driver->ops->setup == NULL)
    {
      return -EINVAL;
    }

  if (priv->driver != NULL)
    {
      return -EBUSY;
    }

  priv->driver = driver;

  ret = CLASS_BIND(driver, &priv->usbdev);
  if (ret < 0)
    {
      priv->driver = NULL;
      return ret;
    }

  priv->ep0state = SF57_EP0_IDLE;

  /* Connect now that a class driver is bound. */

  putreg8(getreg8(SF57_USBC_POWER) | USB_POWER_SOFTCONN, SF57_USBC_POWER);
  priv->connected = true;
  return OK;
}

int usbdev_unregister(FAR struct usbdevclass_driver_s *driver)
{
  FAR struct sf57_usbdev_s *priv = &g_sf57_usbdev;

  if (driver != priv->driver)
    {
      return -EINVAL;
    }

  putreg8(getreg8(SF57_USBC_POWER) & ~USB_POWER_SOFTCONN, SF57_USBC_POWER);
  priv->connected = false;

  CLASS_DISCONNECT(driver, &priv->usbdev);
  CLASS_UNBIND(driver, &priv->usbdev);

  priv->driver = NULL;
  return OK;
}

#endif /* CONFIG_SF57_USBDEV && CONFIG_USBDEV */
