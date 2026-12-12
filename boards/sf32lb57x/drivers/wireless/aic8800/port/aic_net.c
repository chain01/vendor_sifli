/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aic_net.c
 *
 * Bridge AIC Ethernet frames and control callbacks to NuttX netdev.
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <string.h>

#include <nuttx/atomic.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>
#include <nuttx/net/netdev_lowerhalf.h>
#include <nuttx/net/ethernet.h>
#include <nuttx/net/netdev.h>
#include <nuttx/semaphore.h>
#include <syslog.h>
#include <debug.h>
#include <net/if.h>

#include "aic_cfg.h"
#include "aic_co_list.h"
#include "netif_api.h"
#include "netif_port.h"
#include "aic_wifi_priv.h"

extern int aic_net_if_vif_ready(net_if_t net_if);

#define SF57_AIC_TXBUF_CNT 64
#define SF57_AIC_TXBUF_TH  (SF57_AIC_TXBUF_CNT / 2 - 2)

#define SF57_AIC_RX_COUNT 64
#define SF57_AIC_NETIF_COUNT 4

static unsigned int g_tx_reserved;

struct sf57_aic_if_s
{
  net_if_t handle;
  void *vif;
  uint32_t ip;
  uint32_t mask;
  uint32_t gateway;
  bool used;
  bool up;
};

static struct
{
  struct netdev_lowerhalf_s lower;
  spinlock_t rx_lock;
  netpkt_t *rx_queue[SF57_AIC_RX_COUNT];
  uint8_t rx_head;
  uint8_t rx_tail;
  uint8_t rx_count;
  bool registered;
  bool mac_valid;
  bool dhcp_started;
} g_aic_net;

static struct sf57_aic_if_s g_aic_if[SF57_AIC_NETIF_COUNT];
struct aic_netif_dev netif_dev;

static int sf57_aic_ifup(FAR struct netdev_lowerhalf_s *dev)
{
  (void)dev;

  /* Keep the AIC vif state in sync with the NuttX interface state. */

  aicwf_net_if_up(aicwf_net_if_get(0));
  return OK;
}

static int sf57_aic_ifdown(FAR struct netdev_lowerhalf_s *dev)
{
  netdev_lower_carrier_off(dev);
  aicwf_net_if_down(aicwf_net_if_get(0));
  return OK;
}

static void sf57_aic_tx_tag_release(struct net_tx_buf_tag *tag);

static struct net_tx_buf_tag *sf57_aic_tx_tag_alloc(void)
{
  struct net_tx_buf_tag *tag = NULL;
  int ret = aicwf_rtos_semaphore_wait(netif_dev.net_tx_buf_sema, 100);
  if (ret == 0)
    {
      aicwf_rtos_mutex_lock(netif_dev.net_tx_buf_mutex, -1);
      tag = (struct net_tx_buf_tag *)aic_co_list_pop_front(
                                     &netif_dev.net_tx_buf_free_list);
      if (tag != NULL)
        {
          netif_dev.net_tx_buf_cnt--;
        }

      aicwf_rtos_mutex_unlock(netif_dev.net_tx_buf_mutex);
    }

  return tag;
}

static int sf57_aic_transmit(FAR struct netdev_lowerhalf_s *dev,
                             FAR netpkt_t *pkt)
{
  unsigned int length = netpkt_getdatalen(dev, pkt);
  net_if_t handle = aicwf_net_if_get(0);
  struct net_tx_buf_tag *tag;
  net_buf_tx_t *sent_pkt;
  unsigned int reserved;
  int ret;

  if (length < ETH_HDRLEN || length > CONFIG_NET_ETH_PKTSIZE)
    {
      return -EMSGSIZE;
    }

  if (!netif_dev.net_inited || !aic_net_if_vif_ready(handle))
    {
      return -EAGAIN;
    }

  tag = sf57_aic_tx_tag_alloc();
  if (tag == NULL)
    {
      return -EAGAIN;
    }

  reserved = g_tx_reserved ? g_tx_reserved : aic_offsetof();
  if (tag->buf == NULL)
    {
      sf57_aic_tx_tag_release(tag);
      return -ENOMEM;
    }

  /* Copy netpkt directly into the pre-allocated pooled TX buffer (single copy,
   * zero per-packet malloc/free).
   */

  ret = netpkt_copyout(dev, tag->buf + reserved, pkt, length, 0);
  if (ret < 0)
    {
      sf57_aic_tx_tag_release(tag);
      return ret;
    }

  tag->pmsg = NULL;
  sent_pkt = &tag->pkt_hdr;
  sent_pkt->data_ptr = tag->buf + reserved;
  sent_pkt->frag_next = NULL;
  sent_pkt->data_len = length;
  sent_pkt->net_id = 0;
  sent_pkt->pkt_type = TCPIP_PKTTYPE_ETHER;

  aic_tx_start(handle, sent_pkt, NULL, NULL);

  netpkt_free(dev, pkt, NETPKT_TX);
  netdev_lower_txdone(dev);
  return 0;
}

static FAR netpkt_t *sf57_aic_receive(FAR struct netdev_lowerhalf_s *dev)
{
  irqstate_t flags;
  netpkt_t *pkt;

  flags = spin_lock_irqsave(&g_aic_net.rx_lock);
  if (g_aic_net.rx_count == 0)
    {
      spin_unlock_irqrestore(&g_aic_net.rx_lock, flags);
      return NULL;
    }

  pkt = g_aic_net.rx_queue[g_aic_net.rx_head];
  g_aic_net.rx_queue[g_aic_net.rx_head] = NULL;
  g_aic_net.rx_head = (g_aic_net.rx_head + 1) % SF57_AIC_RX_COUNT;
  g_aic_net.rx_count--;
  spin_unlock_irqrestore(&g_aic_net.rx_lock, flags);


  return pkt;
}

static const struct netdev_ops_s g_aic_net_ops =
{
  .ifup     = sf57_aic_ifup,
  .ifdown   = sf57_aic_ifdown,
  .transmit = sf57_aic_transmit,
  .receive  = sf57_aic_receive,
};

struct netdev_lowerhalf_s *sf57_aicwifi_netdev(void)
{
  return &g_aic_net.lower;
}

int sf57_aic_net_register(void)
{
  struct netdev_lowerhalf_s *lower = &g_aic_net.lower;
  int ret;

  if (g_aic_net.registered)
    {
      return 0;
    }

  memset(&g_aic_net, 0, sizeof(g_aic_net));
  spin_lock_init(&g_aic_net.rx_lock);
  lower->ops = &g_aic_net_ops;
  lower->rxtype = NETDEV_RX_DIRECT;
  lower->priority = 120;
  atomic_set(&lower->quota[NETPKT_TX], 48);
  atomic_set(&lower->quota[NETPKT_RX], SF57_AIC_RX_COUNT);
  lower->netdev.d_lltype = NET_LL_ETHERNET;

  ret = netdev_lower_register(lower, NET_LL_ETHERNET);
  if (ret == 0)
    {
      g_aic_net.registered = true;
      /* The radio publishes its own address after firmware startup. */
      netdev_lower_carrier_off(lower);
    }

  return ret;
}

void sf57_aicwifi_set_link(bool connected)
{
  if (!g_aic_net.registered)
    {
      return;
    }

  if (connected && g_aic_net.mac_valid)
    {
      netdev_lower_carrier_on(&g_aic_net.lower);
    }
  else
    {
      netdev_lower_carrier_off(&g_aic_net.lower);
    }
}

void sf57_aicwifi_rx_frame(const uint8_t *frame, uint16_t length)
{
  struct netdev_lowerhalf_s *lower = &g_aic_net.lower;
  netpkt_t *pkt;
  irqstate_t flags;

  if (!g_aic_net.registered || frame == NULL || length < ETH_HDRLEN ||
      length > CONFIG_NET_ETH_PKTSIZE)
    {
      return;
    }

  pkt = netpkt_alloc(lower, NETPKT_RX);
  if (pkt == NULL)
    {
      return;
    }

  if (netpkt_copyin(lower, pkt, frame, length, 0) < 0 ||
      netpkt_setdatalen(lower, pkt, length) < 0)
    {
      netpkt_free(lower, pkt, NETPKT_RX);
      return;
    }

  flags = spin_lock_irqsave(&g_aic_net.rx_lock);
  if (g_aic_net.rx_count == SF57_AIC_RX_COUNT)
    {
      spin_unlock_irqrestore(&g_aic_net.rx_lock, flags);
      netpkt_free(lower, pkt, NETPKT_RX);
      return;
    }

  g_aic_net.rx_queue[g_aic_net.rx_tail] = pkt;
  g_aic_net.rx_tail = (g_aic_net.rx_tail + 1) % SF57_AIC_RX_COUNT;
  g_aic_net.rx_count++;
  spin_unlock_irqrestore(&g_aic_net.rx_lock, flags);
  netdev_lower_rxready(lower);
}

static struct sf57_aic_if_s *sf57_aic_if_get(net_if_t handle)
{
  for (unsigned int i = 0; i < SF57_AIC_NETIF_COUNT; i++)
    {
      if (g_aic_if[i].used &&
          (handle == NULL || g_aic_if[i].handle == handle))
        {
          return &g_aic_if[i];
        }
    }

  return NULL;
}

int aicwf_net_if_add(net_if_t *handle, const uint32_t *ip,
                     const uint32_t *mask, const uint32_t *gateway,
                     void *vif)
{
  if (handle == NULL)
    {
      return -EINVAL;
    }

  struct sf57_aic_if_s *slot = sf57_aic_if_get(*handle);
  if (slot == NULL)
    {
      for (unsigned int i = 0; i < SF57_AIC_NETIF_COUNT; i++)
        {
          if (!g_aic_if[i].used)
            {
              slot = &g_aic_if[i];
              memset(slot, 0, sizeof(*slot));
              slot->used = true;
              slot->handle = (net_if_t)slot;
              break;
            }
        }
    }

  if (slot == NULL)
    {
      return -ENOMEM;
    }

  slot->vif = vif;
  if (ip) slot->ip = *ip;
  if (mask) slot->mask = *mask;
  if (gateway) slot->gateway = *gateway;
  *handle = slot->handle;
  return 0;
}

int aicwf_net_if_get_name(net_if_t handle, char *buffer, int length)
{
  /* The AIC FHOST name is separate from NuttX's eth0 device. AIC reserves
   * four bytes for this name, and its reference ports use wl0.
   */
  static const char name[] = "wl0";

  if (buffer == NULL || length < sizeof(name))
    {
      (void)handle;
      return 0;
    }

  memcpy(buffer, name, sizeof(name));
  return sizeof(name) - 1;
}

int aicwf_net_if_get_wifi_idx(net_if_t handle)
{
  return sf57_aic_if_get(handle) ? 0 : -1;
}

void aicwf_net_if_up(net_if_t handle)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  if (slot) slot->up = true;
}

void aicwf_net_if_down(net_if_t handle)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  if (slot) slot->up = false;
  sf57_aicwifi_set_link(false);
}

void aicwf_net_if_set_default(net_if_t handle)
{
  (void)handle;
}

void aicwf_net_if_set_ip(net_if_t handle, uint32_t ip, uint32_t mask,
                         uint32_t gateway)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  if (!slot) return;
  slot->ip = ip;
  slot->mask = mask;
  slot->gateway = gateway;
}

int aicwf_net_if_get_ip(net_if_t handle, uint32_t *ip, uint32_t *mask,
                        uint32_t *gateway)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  if (!slot) return -ENOENT;
  if (ip) *ip = slot->ip;
  if (mask) *mask = slot->mask;
  if (gateway) *gateway = slot->gateway;
  return 0;
}

int sf57_aic_load_mac(void)
{
  const uint8_t *mac = aic_get_mac_address();
  static const uint8_t zero[IFHWADDRLEN];

  if (mac == NULL || (mac[0] & 1u) != 0 ||
      memcmp(mac, zero, IFHWADDRLEN) == 0)
    {
      g_aic_net.mac_valid = false;
      sf57_aicwifi_set_link(false);
      return -EADDRNOTAVAIL;
    }

  memcpy(g_aic_net.lower.netdev.d_mac.ether.ether_addr_octet, mac,
         IFHWADDRLEN);
  g_aic_net.mac_valid = true;
  return OK;
}

void aicwf_net_if_update_mac(net_if_t handle)
{
  (void)handle;
  sf57_aic_load_mac();
}

void aicwf_net_if_release_all(void)
{
  memset(g_aic_if, 0, sizeof(g_aic_if));
}

int aicwf_net_init(void)
{
  int ret = -ENOMEM;
  if (netif_dev.net_inited) return 0;
  memset(&netif_dev, 0, sizeof(netif_dev));
  aic_co_list_init(&netif_dev.net_tx_buf_free_list);
  if (aicwf_rtos_mutex_create(&netif_dev.l2_mutex, "aic_l2") != 0 ||
      aicwf_rtos_semaphore_create(&netif_dev.l2_semaphore, "aic_l2_sem", 1, 0) != 0 ||
      aicwf_rtos_mutex_create(&netif_dev.net_tx_buf_mutex, "aic_tx") != 0 ||
      aicwf_rtos_semaphore_create(&netif_dev.net_tx_buf_sema, "aic_tx_sem",
                                  SF57_AIC_TXBUF_CNT, 0) != 0)
    {
      goto failed;
    }

  /* Pre-allocate the TX buffer tag pool with persistent packet buffers so
   * hot-path TX avoids per-packet heap allocation and double copies.
   */

  g_tx_reserved = aic_offsetof();
  for (unsigned int i = 0; i < SF57_AIC_TXBUF_CNT; i++)
    {
      struct net_tx_buf_tag *tag = aicwf_rtos_malloc(sizeof(*tag));

      if (tag == NULL)
        {
          goto failed;
        }

      memset(tag, 0, sizeof(*tag));
      tag->buf = aicwf_rtos_malloc(g_tx_reserved + CONFIG_NET_ETH_PKTSIZE);
      if (tag->buf == NULL)
        {
          aicwf_rtos_free(tag);
          goto failed;
        }

      aic_co_list_push_back(&netif_dev.net_tx_buf_free_list, &tag->hdr);
      netif_dev.net_tx_buf_cnt++;
      int posted = aicwf_rtos_semaphore_signal(netif_dev.net_tx_buf_sema, false);
      if (posted < 0)
        {
          ret = posted;
          goto failed;
        }
    }

  netif_dev.net_inited = true;
  return 0;

failed:
  /* The flow-control threshold assumes a full pool. No tags have been
   * handed out yet, so the ordinary deinit path owns every allocation.
   */
  aicwf_net_deinit();
  return ret;
}

void aicwf_net_deinit(void)
{
  for (;;)
    {
      struct net_tx_buf_tag *tag =
        (struct net_tx_buf_tag *)aic_co_list_pop_front(
          &netif_dev.net_tx_buf_free_list);

      if (tag == NULL)
        {
          break;
        }

      if (tag->buf != NULL)
        {
          aicwf_rtos_free(tag->buf);
        }

      aicwf_rtos_free(tag);
    }

  netif_dev.net_inited = false;
  g_tx_reserved = 0;
  if (netif_dev.l2_mutex) aicwf_rtos_mutex_delete(netif_dev.l2_mutex);
  if (netif_dev.l2_semaphore) aicwf_rtos_semaphore_delete(netif_dev.l2_semaphore);
  if (netif_dev.net_tx_buf_mutex)
    aicwf_rtos_mutex_delete(netif_dev.net_tx_buf_mutex);
  if (netif_dev.net_tx_buf_sema)
    aicwf_rtos_semaphore_delete(netif_dev.net_tx_buf_sema);
  memset(&netif_dev, 0, sizeof(netif_dev));
}

void aicwf_net_predeinit(void)
{
}

uint8_t aicwf_net_if_is_up(net_if_t handle)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  return slot != NULL && slot->up;
}

void aicwf_netif_mode_switch(uint8_t mode)
{
  (void)mode;
}

uint8_t aicwf_net_if_dhcp_done(uint8_t act)
{
  FAR struct net_driver_s *driver;
  struct sf57_aic_if_s *slot;

  (void)act;

  driver = netdev_findbyname("eth0");
  if (driver == NULL)
    {
      return 0;
    }

  slot = sf57_aic_if_get(aicwf_net_if_get(0));
  if (driver->d_ipaddr != 0)
    {
      if (slot) slot->ip = driver->d_ipaddr;
      return 1;
    }

  return 0;
}

void aicwf_net_if_plat_init(void)
{
}

net_if_t aicwf_net_if_get(uint8_t index)
{
  return index < SF57_AIC_NETIF_COUNT && g_aic_if[index].used ?
         g_aic_if[index].handle : (net_if_t)&g_aic_if[0];
}

net_if_t aicwf_net_if_from_vif_idx(int index)
{
  return index == 0 ? aicwf_net_if_get(0) : NULL;
}

net_buf_tx_t *aicwf_net_buf_tx_alloc(const uint8_t *data, uint32_t length)
{
  net_buf_tx_t *buffer;
  if (!data || length < ETH_HDRLEN || length > CONFIG_NET_ETH_PKTSIZE)
    {
      return NULL;
    }

  unsigned int reserved = aic_offsetof();
  buffer = aicwf_rtos_malloc(sizeof(*buffer) + reserved + length);
  if (!buffer) return NULL;
  memset(buffer, 0, sizeof(*buffer) + reserved + length);
  buffer->data_ptr = (uint8_t *)buffer + sizeof(*buffer) + reserved;
  memcpy(buffer->data_ptr, data, length);
  buffer->data_len = length;
  buffer->pkt_type = TCPIP_PKTTYPE_MAX;
  return buffer;
}

static void sf57_aic_tx_tag_release(struct net_tx_buf_tag *tag)
{
  aicwf_rtos_mutex_lock(netif_dev.net_tx_buf_mutex, -1);
  aic_co_list_push_back(&netif_dev.net_tx_buf_free_list, &tag->hdr);
  netif_dev.net_tx_buf_cnt++;
  aicwf_rtos_mutex_unlock(netif_dev.net_tx_buf_mutex);
  aicwf_rtos_semaphore_signal(netif_dev.net_tx_buf_sema, false);
}

void aicwf_net_buf_tx_free(net_buf_tx_t *buffer)
{
  if (buffer == NULL)
    {
      return;
    }

  if (buffer->pkt_type == TCPIP_PKTTYPE_MAX)
    {
      aicwf_rtos_free(buffer);
      return;
    }

  if (buffer->pkt_type == TCPIP_PKTTYPE_ETHER)
    {
      struct net_tx_buf_tag *tag =
        (struct net_tx_buf_tag *)((uint8_t *)buffer -
                                  sizeof(struct aic_co_list_hdr));

      if (tag->pmsg != NULL)
        {
          if (tag->pmsg != tag->buf)
            {
              aicwf_platform_net_buf_tx_free(tag->pmsg);
            }

          tag->pmsg = NULL;
        }

      /* Retain pre-allocated tag->buf for zero-malloc reuse. */

      sf57_aic_tx_tag_release(tag);
      return;
    }

  aicwf_rtos_free(buffer);
}

bool aicwf_net_buf_tx_free_list_is_full(void)
{
  uint32_t count;

  aicwf_rtos_mutex_lock(netif_dev.net_tx_buf_mutex, -1);
  count = aic_co_list_cnt(&netif_dev.net_tx_buf_free_list);
  aicwf_rtos_mutex_unlock(netif_dev.net_tx_buf_mutex);

  return count <= SF57_AIC_TXBUF_TH;
}

uint8_t *aicwf_net_buf_rx_alloc(uint32_t length)
{
  return aicwf_rtos_malloc(length);
}

void aicwf_net_buf_rx_free(void *message)
{
  aicwf_rtos_free(message);
}

int aicwf_tx_eth_data_process(uint8_t *data, uint32_t length, void *message)
{
  return aicwf_tx_eth_data_process_if(aicwf_net_if_get(0), data, length,
                                      message);
}

int aicwf_tx_eth_data_process_if(net_if_t handle, uint8_t *data,
                                 uint32_t length, void *message)
{
  struct net_tx_buf_tag *tag = NULL;
  net_buf_tx_t *sent_pkt;
  unsigned int reserved;
  int ret;

  if (data == NULL || length < ETH_HDRLEN ||
      length > CONFIG_NET_ETH_PKTSIZE)
    {
      return -EMSGSIZE;
    }

  if (handle == NULL)
    {
      handle = aicwf_net_if_get(0);
    }

  if (!aic_net_if_vif_ready(handle))
    {
      return -EAGAIN;
    }

  reserved = g_tx_reserved ? g_tx_reserved : aic_offsetof();
  (void)ret;

  tag = sf57_aic_tx_tag_alloc();
  if (tag == NULL)
    {
      aicwf_platform_net_buf_tx_free(message);
      return -ENOMEM;
    }

  if (tag->buf == NULL)
    {
      sf57_aic_tx_tag_release(tag);
      aicwf_platform_net_buf_tx_free(message);
      return -ENOMEM;
    }

  tag->pmsg = NULL;
  memcpy(tag->buf + reserved, data, length);

  sent_pkt = &tag->pkt_hdr;
  sent_pkt->data_ptr = tag->buf + reserved;
  sent_pkt->frag_next = NULL;
  sent_pkt->data_len = length;
  sent_pkt->net_id = 0;
  sent_pkt->pkt_type = TCPIP_PKTTYPE_ETHER;

  aicwf_platform_net_buf_tx_free(message);
  aic_tx_start(handle, sent_pkt, NULL, NULL);
  return 0;
}

int aicwf_rx_eth_data_process(uint8_t *data, uint16_t length, net_if_t handle,
                              void *lwip_msg, uint8_t is_reorder)
{
  (void)handle;
  (void)is_reorder;
  sf57_aicwifi_rx_frame(data, length);
  if (lwip_msg != NULL)
    {
      aicwf_platform_net_buf_rx_free(lwip_msg);
    }

  return 0;
}

int aicwf_net_dhcp_start(net_if_t handle)
{
  (void)handle;
  g_aic_net.dhcp_started = true;
  return 0;
}

void aicwf_net_dhcp_stop(net_if_t handle)
{
  (void)handle;
  g_aic_net.dhcp_started = false;
}

int aicwf_net_dhcp_start_status(void)
{
  return g_aic_net.dhcp_started;
}

int aicwf_net_dhcp_release(net_if_t handle)
{
  (void)handle;
  g_aic_net.dhcp_started = false;
  return 0;
}

int aicwf_net_dhcp_address_obtained(net_if_t handle)
{
  struct sf57_aic_if_s *slot = sf57_aic_if_get(handle);
  return slot && slot->ip != 0 ? 0 : -EAGAIN;
}

int aicwf_net_set_dns(uint32_t dns)
{
  (void)dns;
  return 0;
}

int aicwf_net_get_dns(uint32_t *dns)
{
  if (dns) *dns = 0;
  return 0;
}

uint32_t aicwf_net_if_get_tousedip(void) { return netif_dev.used_ip; }
void aicwf_net_if_set_tousedip(uint32_t ip) { netif_dev.used_ip = ip; }
uint32_t aicwf_net_if_get_netmask(void) { return netif_dev.netmask; }
void aicwf_net_if_set_netmask(uint32_t mask) { netif_dev.netmask = mask; }

void *aicwf_platform_net_buf_rx_alloc(uint32_t length)
{
  return kmm_malloc(length);
}
void *aicwf_platform_net_buf_rx_alloc_copy(const uint8_t *data, uint32_t length)
{
  uint8_t *buffer = kmm_malloc(length);
  if (buffer) memcpy(buffer, data, length);
  return buffer;
}
void *aicwf_platform_net_buf_rx_desc(uint8_t *buffer)
{
  return buffer;
}
void aicwf_platform_net_buf_rx_free(void *ref) { kmm_free(ref); }
void aicwf_platform_net_buf_tx_free(void *ref) { (void)ref; }
void aicwf_platform_nocopy_aggr_copy(void *message, const uint8_t *source,
                                     uint32_t length, uint8_t *destination)
{
  (void)message;
  memcpy(destination, source, length);
}
uint8_t *aicwf_platform_net_buf_rx_data(void *ref) { return ref; }
void *aicwf_platform_rx_zero_copy(uint8_t *data, uint32_t length, void *node)
{
  (void)data; (void)length; (void)node;
  return NULL;
}
void aicwf_rx_zcopy_deinit(void) { }

void aicwf_net_if_dhcp_server_start(net_if_t handle) { (void)handle; }
void aicwf_net_if_dhcp_server_stop(net_if_t handle) { (void)handle; }
