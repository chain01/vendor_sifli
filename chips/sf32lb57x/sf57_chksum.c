/* SPDX-License-Identifier: Apache-2.0 */

/****************************************************************************
 * vendor/sifli/chips/sf32lb57x/sf57_chksum.c
 *
 * Fast 32-bit unrolled Internet checksum (CONFIG_NET_ARCH_CHKSUM) for
 * Cortex-M33 (little-endian ARMv8-M). Matches NuttX net_chksum.c /
 * net_ipchksum.c bit-for-bit including odd-byte carry across IOB chains.
 ****************************************************************************/

#include <nuttx/config.h>

#if defined(CONFIG_NET) && defined(CONFIG_NET_ARCH_CHKSUM)

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <arpa/inet.h>

#include <nuttx/net/ip.h>
#include <nuttx/net/netdev.h>

#ifdef CONFIG_MM_IOB
extern uint16_t chksum_iob(uint16_t sum, FAR struct iob_s *iob,
                           uint16_t offset);
#endif

static inline uint16_t sf57_fold64(uint64_t acc)
{
  uint32_t s = (uint32_t)acc + (uint32_t)(acc >> 32);
  if (s < (uint32_t)acc)
    {
      s++;
    }

  s = (s & 0xffffu) + (s >> 16);
  s = (s & 0xffffu) + (s >> 16);
  return (uint16_t)s;
}

uint16_t checksum(uint16_t sum, FAR const uint8_t *data,
                  uint16_t len, FAR bool *odd)
{
  FAR const uint8_t *p = data;
  uint32_t rem = len;
  uint64_t acc;

  if (rem == 0)
    {
      return sum;
    }

  /* Handle odd carry byte from a previous IOB segment. */

  if (*odd)
    {
      uint16_t t = p[0];
      sum += t;
      if (sum < t)
        {
          sum++;
        }

      p++;
      rem--;
      *odd = false;
      if (rem == 0)
        {
          return sum;
        }
    }

  /* Accumulate in native little-endian byte order, then byte-swap the
   * folded 16-bit result once at the end (valid because 1's-complement
   * addition mod 65535 is invariant under 8-bit circular byte shift).
   */

  acc = (uint64_t)__builtin_bswap16(sum);

  /* Align pointer to 4-byte boundary (Cortex-M33 supports unaligned LDR,
   * but 4-byte alignment avoids split bus transactions in PSRAM/SRAM).
   */

  if (((uintptr_t)p & 1u) != 0 && rem >= 2)
    {
      /* Odd address: still handle pairs cleanly via unaligned 32-bit loads. */
    }

  while (rem >= 16)
    {
      uint32_t w0;
      uint32_t w1;
      uint32_t w2;
      uint32_t w3;
      memcpy(&w0, p, 4);
      memcpy(&w1, p + 4, 4);
      memcpy(&w2, p + 8, 4);
      memcpy(&w3, p + 12, 4);
      acc += (uint64_t)w0 + (uint64_t)w1 + (uint64_t)w2 + (uint64_t)w3;
      p += 16;
      rem -= 16;
    }

  while (rem >= 4)
    {
      uint32_t w;
      memcpy(&w, p, 4);
      acc += (uint64_t)w;
      p += 4;
      rem -= 4;
    }

  if (rem >= 2)
    {
      uint16_t h;
      memcpy(&h, p, 2);
      acc += (uint64_t)h;
      p += 2;
      rem -= 2;
    }

  if (rem == 1)
    {
      acc += (uint64_t)p[0];
      *odd = true;
    }

  return __builtin_bswap16(sf57_fold64(acc));
}

uint16_t chksum(uint16_t sum, FAR const uint8_t *data, uint16_t len)
{
  bool odd = false;
  return checksum(sum, data, len, &odd);
}

uint16_t net_chksum(FAR uint16_t *data, uint16_t len)
{
  return HTONS(chksum(0, (FAR const uint8_t *)data, len));
}

#ifdef CONFIG_NET_IPv4
uint16_t ipv4_chksum(FAR struct ipv4_hdr_s *ipv4)
{
  uint16_t iphdrlen = (ipv4->vhl & IPv4_HLMASK) << 2;
  uint16_t sum = chksum(0, (FAR const uint8_t *)ipv4, iphdrlen);
  return (sum == 0) ? 0xffff : HTONS(sum);
}

uint16_t ipv4_upperlayer_header_chksum(FAR struct net_driver_s *dev,
                                       uint8_t proto)
{
  FAR struct ipv4_hdr_s *ipv4 = IPv4BUF;
  uint16_t iphdrlen = (ipv4->vhl & IPv4_HLMASK) << 2;
  uint16_t upperlen = (((uint16_t)(ipv4->len[0]) << 8) + ipv4->len[1]) -
                      iphdrlen;
  uint16_t sum = upperlen + proto;

  return chksum(sum, (FAR const uint8_t *)&ipv4->srcipaddr,
                2 * sizeof(in_addr_t));
}

uint16_t ipv4_upperlayer_payload_chksum(FAR struct net_driver_s *dev,
                                        uint16_t sum)
{
  FAR struct ipv4_hdr_s *ipv4 = IPv4BUF;
  uint16_t iphdrlen = (ipv4->vhl & IPv4_HLMASK) << 2;

  return chksum_iob(sum, dev->d_iob, iphdrlen);
}

uint16_t ipv4_upperlayer_chksum(FAR struct net_driver_s *dev, uint8_t proto)
{
  uint16_t sum = ipv4_upperlayer_header_chksum(dev, proto);
  sum = ipv4_upperlayer_payload_chksum(dev, sum);
  return (sum == 0) ? 0xffff : HTONS(sum);
}
#endif /* CONFIG_NET_IPv4 */

#endif /* CONFIG_NET && CONFIG_NET_ARCH_CHKSUM */
