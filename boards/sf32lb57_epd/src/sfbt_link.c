/* SPDX-License-Identifier: Apache-2.0 */
/* Explicit, time-bounded BLE peripheral fixture for the EPD bench.
 * Single peer, fixed read-only GAP/GATT/DIS, ATT MTU 23. No bonding,
 * application data, storage, or inbound control of the board.
 */

#include <nuttx/config.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ATT_MTU 23
#define END_HANDLE 9

static uint16_t le16(const uint8_t *p)
{
  return p[0] | (p[1] << 8);
}

static void set16(uint8_t *p, uint16_t value)
{
  p[0] = value;
  p[1] = value >> 8;
}

static uint32_t now_ms(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint32_t)t.tv_sec * 1000u + t.tv_nsec / 1000000u;
}

static int read_n(int fd, uint8_t *p, unsigned int n, uint32_t end)
{
  struct pollfd fds = { .fd = fd, .events = POLLIN };

  while (n)
    {
      int left = (int32_t)(end - now_ms());
      if (left <= 0 || poll(&fds, 1, left) != 1 || !(fds.revents & POLLIN))
        {
          return -ETIMEDOUT;
        }

      ssize_t bytes = read(fd, p, n);
      if (bytes <= 0)
        {
          return -EIO;
        }

      p += bytes;
      n -= bytes;
    }

  return 0;
}

/* H4 framing. Reject packets larger than the local LE test can handle. */

static int next_packet(int fd, uint8_t *p, uint32_t end)
{
  int ret = read_n(fd, p, 1, end);
  if (ret < 0)
    {
      return ret;
    }

  if (p[0] != 2 && p[0] != 4)
    {
      return -EPROTO;
    }

  int hdr = p[0] == 2 ? 5 : 3;
  ret = read_n(fd, p + 1, hdr - 1, end);
  if (ret < 0)
    {
      return ret;
    }

  unsigned int len = p[0] == 2 ? le16(p + 3) : p[2];
  if (len > 255)
    {
      return -EMSGSIZE;
    }

  ret = read_n(fd, p + hdr, len, end);
  return ret < 0 ? ret : hdr + (int)len;
}

static int send_acl(int fd, unsigned int handle, uint16_t cid,
                    const uint8_t *payload, size_t len)
{
  uint8_t p[9 + ATT_MTU] = {2};
  if (len > ATT_MTU)
    {
      return -EMSGSIZE;
    }

  set16(p + 1, handle);
  set16(p + 3, len + 4);
  set16(p + 5, len);
  set16(p + 7, cid);
  memcpy(p + 9, payload, len);
  return write(fd, p, len + 9) == len + 9 ? 0 : -EIO;
}

/* ATT attribute handles are the indices of this table. */

struct attr_s
{
  uint16_t uuid;
  uint8_t length;
  uint8_t data[16];
};

static const struct attr_s attrs[] =
{
  {0, 0, {0}},
  {0x2800, 2, {0x00, 0x18}},
  {0x2803, 5, {2, 3, 0, 0, 0x2a}},
  {0x2a00, 9, "Vela57-PM"},
  {0x2803, 5, {2, 5, 0, 1, 0x2a}},
  {0x2a01, 2, {0, 0}},
  {0x2800, 2, {1, 0x18}},
  {0x2800, 2, {0x0a, 0x18}},
  {0x2803, 5, {2, 9, 0, 0x24, 0x2a}},
  {0x2a24, 13, "SF32LB57GY-R5"}
};

static int att_reply(const uint8_t *p, unsigned int len, uint8_t *out)
{
  uint8_t err = 6;
  uint16_t start = len >= 3 ? le16(p + 1) : 0;
  uint16_t end = len >= 5 ? le16(p + 3) : 0;
  unsigned int n = 2;

  if (!len || len > ATT_MTU || (p[0] & 0x40))
    {
      return 0;
    }

  if (p[0] == 2 && len == 3)
    {
      out[0] = 3;
      set16(out + 1, ATT_MTU);
      return 3;
    }

  if (!start || start > END_HANDLE)
    {
      err = start > END_HANDLE && p[0] != 10 ? 10 : 1;
    }
  else if (p[0] == 10 && len == 3)
    {
      out[0] = 11;
      memcpy(out + 1, attrs[start].data, attrs[start].length);
      return 1 + attrs[start].length;
    }
  else if (p[0] == 4 && len == 5)
    {
      out[0] = 5;
      out[1] = 1;
      for (int i = start; i <= end && i <= END_HANDLE && n + 4 <= ATT_MTU; i++)
        {
          set16(out + n, i);
          set16(out + n + 2, attrs[i].uuid);
          n += 4;
        }

      err = 10;
    }
  else if (p[0] == 8 || p[0] == 16 || p[0] == 6)
    {
      err = 10;
      out[0] = p[0] + 1;
      if (p[0] == 6)
        {
          n = 1;
        }

      if (len == (p[0] == 6 ? 9u : 7u))
        {
          uint16_t uuid = le16(p + 5);
          for (int i = start; i <= end && i <= END_HANDLE; i++)
            {
              if (attrs[i].uuid != uuid)
                {
                  continue;
                }

              if (p[0] == 16 || p[0] == 6)
                {
                  if (uuid != 0x2800 ||
                      (p[0] == 6 && le16(p + 7) != le16(attrs[i].data)))
                    {
                      continue;
                    }

                  if (n + 6 > ATT_MTU)
                    {
                      break;
                    }

                  set16(out + n, i);
                  set16(out + n + 2, i == 1 ? 5 : i == 6 ? 6 : END_HANDLE);
                  n += 4;
                  if (p[0] == 16)
                    {
                      out[1] = 6;
                      memcpy(out + n, attrs[i].data, 2);
                      n += 2;
                    }
                }
              else
                {
                  unsigned int size = 2 + attrs[i].length;
                  if (n + size > ATT_MTU || (n > 2 && size != out[1]))
                    {
                      break;
                    }

                  out[1] = size;
                  set16(out + n, i);
                  memcpy(out + n + 2, attrs[i].data, size - 2);
                  n += size;
                }
            }
        }
    }
  else if (p[0] == 18)
    {
      err = 3;
    }

  if (n > 2)
    {
      return n;
    }

  out[0] = 1;
  out[1] = p[0];
  set16(out + 2, start);
  out[4] = err;
  return 5;
}

static int enable_adv(int fd)
{
  static const uint8_t cmds[][36] =
    {
      {1, 3, 12, 0},
      {1, 1, 12, 8, 0xff, 0xff, 0xfb, 0xff, 7, 0xf8, 0xbf, 0x3d},
      {1, 1, 32, 8, 0x1d},
      {1, 5, 32, 6, 0x84, 0x57, 0x51, 0x0a, 0x57, 0xc2},
      {1, 6, 32, 15, 160, 0, 160, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 7, 0},
      {1, 8, 32, 32, 18, 2, 1, 6, 3, 3, 0x0a, 0x18, 10, 9,
       'V', 'e', 'l', 'a', '5', '7', '-', 'P', 'M'},
      {1, 10, 32, 1, 1}
    };

  uint8_t p[260];
  for (unsigned int i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
    {
      const uint8_t *cmd = cmds[i];
      int len = 4 + cmd[3];
      if (write(fd, cmd, len) != len)
        {
          return -EIO;
        }

      uint32_t end = now_ms() + 1500;
      for (;;)
        {
          int rx = next_packet(fd, p, end);
          if (rx < 0)
            {
              return rx;
            }

          if (rx >= 7 && p[0] == 4 && p[1] == 0x0e &&
              le16(p + 4) == le16(cmd + 1))
            {
              if (p[6])
                {
                  return -EIO;
                }

              break;
            }
        }
    }

  return 0;
}

static int request_latency(int fd, unsigned int handle, unsigned int latency)
{
  /* 60 ms interval, supervision 6 s. The central decides the final
   * parameters. Only report the accepted values from LE Update Complete.
   */

  uint8_t cmd[18] =
    {
      1, 0x13, 0x20, 14, 0, 0, 48, 0, 48, 0, 0, 0, 0x58, 2, 0, 0, 0, 0
    };
  set16(cmd + 4, handle);
  set16(cmd + 10, latency);
  return write(fd, cmd, sizeof(cmd)) == sizeof(cmd) ? 0 : -EIO;
}

int sfbt_link_test(unsigned int seconds, unsigned int latency)
{
  uint8_t p[260];
  uint8_t out[ATT_MTU];
  unsigned int reads = 0;
  unsigned int packets = 0;
  unsigned int handle = 0xffff;
  int fd = open("/dev/ttyHCI0", O_RDWR | O_NONBLOCK);
  if (fd < 0)
    {
      return 1;
    }

  int ret = enable_adv(fd);
  uint32_t start = now_ms();
  uint32_t end = start + 1000 * seconds;
  if (!ret)
    {
      printf("LINK adv sec=%u\n", seconds);
      fflush(stdout);
    }

  while (!ret)
    {
      int n = next_packet(fd, p, end);
      if (n < 0)
        {
          ret = n;
          break;
        }

      if (p[0] == 4)
        {
          if (n >= 22 && p[1] == 0x3e && p[3] == 1 && !p[4])
            {
              handle = le16(p + 5);
              printf("LINK up interval=%u latency=%u timeout=%u\n",
                     le16(p + 15), le16(p + 17), le16(p + 19));
            }
          else if (n >= 13 && p[1] == 0x3e && p[3] == 3)
            {
              printf("LINK update status=%u interval=%u latency=%u\n",
                     p[4], le16(p + 7), le16(p + 9));
            }
          else if (n >= 7 && p[1] == 15 && le16(p + 5) == 0x2013)
            {
              printf("LINK request status=%u\n", p[3]);
            }
          else if (n >= 7 && p[1] == 5 && le16(p + 4) == handle)
            {
              printf("LINK down reason=%u\n", p[6]);
              break;
            }

          fflush(stdout);
          continue;
        }

      if (n < 10 || (le16(p + 1) & 0xfff) != handle ||
          le16(p + 5) != n - 9)
        {
          ret = -EPROTO;
          break;
        }

      if (le16(p + 7) == 4)
        {
          packets++;
          int len = att_reply(p + 9, n - 9, out);
          if (len > 0)
            {
              ret = send_acl(fd, handle, 4, out, len);
              if (p[9] == 10 && n >= 12 && le16(p + 10) == 9 && !ret)
                {
                  reads++;
                  printf("LINK read=%u ms=%lu\n", reads, now_ms() - start);
                  fflush(stdout);
                  if (latency && reads == 1)
                    {
                      /* Allow discovery and the initial central-initiated
                       * interval change to finish. H4 RX stays enabled.
                       */

                      sleep(2);
                      ret = request_latency(fd, handle, latency);
                    }
                }
            }
        }
      else if (le16(p + 7) == 6 && p[9] == 1)
        {
          static const uint8_t no_pair[] = {5, 5};
          ret = send_acl(fd, handle, 6, no_pair, sizeof(no_pair));
        }
    }

  close(fd);
  printf("LINK end rc=%d packets=%u reads=%u ms=%lu\n",
         ret, packets, reads, now_ms() - start);
  return ret < 0 || !reads;
}
