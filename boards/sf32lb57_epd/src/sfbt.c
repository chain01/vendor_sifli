/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>

/* Test the standard NuttX H4 node, including asynchronous RX after
 * blocking in poll(). Run without another H4 client.
 */

static int event(int fd, uint16_t op, unsigned int *reports)
{
  uint8_t buf[258];
  struct pollfd pfd = { .fd = fd, .events = POLLIN };
  unsigned int used = 0;

  for (unsigned int i = 0; i < 96; i++)
    {
      if (poll(&pfd, 1, 1500) != 1 || !(pfd.revents & POLLIN))
        {
          return -ETIMEDOUT;
        }

      size_t len = used < 3 ? 3 : 3u + buf[2];
      ssize_t n = read(fd, buf + used, len - used);
      if (n <= 0 || buf[0] != 4)
        {
          return -EPROTO;
        }

      used += n;
      if (used >= 3 && used == 3u + buf[2])
        {
          if (op && used >= 7 && buf[1] == 0x0e && buf[4] == (op & 255) &&
              buf[5] == op >> 8)
            {
              return buf[6] ? -EIO : 0;
            }

          if (used >= 5 && buf[1] == 0x3e && buf[3] == 2)
            {
              *reports += buf[4];
              if (!op)
                {
                  return 0;
                }
            }

          used = 0;
        }
    }

  return -EOVERFLOW;
}

static int hci_test(void)
{
  static const uint8_t cmds[][12] =
    {
      {1, 3, 12, 0}, /* Reset */
      {1, 1, 12, 8, 0xff, 0xff, 0xfb, 0xff, 7, 0xf8, 0xbf, 0x3d},
      {1, 1, 32, 8, 2},
      {1, 11, 32, 7, 0, 0x90, 1, 4, 0, 0, 0},
      {1, 12, 32, 2, 1, 1},
      {1, 12, 32, 2, 0, 0},
      {1, 1, 16, 0} /* Read local version */
    };
  static const char path[] = "/dev/ttyHCI0";
  unsigned int reports = 0;
  unsigned int i;
  int scan = 0;
  int ret = 0;
  int fd = open(path, O_RDWR | O_NONBLOCK);

  if (fd < 0)
    {
      printf("H4 open rc=%d\n", -errno);
      return 1;
    }

  for (i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
    {
      const uint8_t *cmd = cmds[i];
      int len = 4 + cmd[3];

      if (i == 5 && !reports)
        {
          scan = event(fd, 0, &reports);
        }
      else if (i == 6)
        {
          usleep(250000);
        }

      if (write(fd, cmd, len) != len)
        {
          ret = -EIO;
          break;
        }

      ret = event(fd, cmd[1] | (cmd[2] << 8), &reports);
      if (ret < 0)
        {
          break;
        }
    }

  close(fd);
  printf("H4 rc=%d path=%s cmds=%u wait=%d reports=%u\n",
         ret, path, i, scan, reports);
  return ret < 0 || scan < 0;
}

extern int sf32_bt_control(int op, unsigned int ms);
extern bool sf32_bt_host_busy(void);

int sfbt_main(int argc, char **argv)
{
  if (argc >= 2 && (!strcmp(argv[1], "link") || !strcmp(argv[1], "hci")) &&
      sf32_bt_host_busy())
    {
      puts("H4 in use");
      return 1;
    }

  if ((argc == 3 || argc == 4) && !strcmp(argv[1], "link"))
    {
      extern int sfbt_link_test(unsigned int seconds, unsigned int latency);
      char *end;
      unsigned long seconds = strtoul(argv[2], &end, 10);
      if (argv[2][0] >= '0' && argv[2][0] <= '9' && !*end &&
          seconds >= 5 && seconds <= 120)
        {
          unsigned long latency = 0;
          if (argc == 4)
            {
              latency = strtoul(argv[3], &end, 10);
              if (argv[3][0] < '0' || argv[3][0] > '9' || *end || latency > 15)
                {
                  return 1;
                }
            }

          return sfbt_link_test(seconds, latency);
        }
    }

  if (argc == 2)
    {
      if (!strcmp(argv[1], "hci"))
        {
          return hci_test();
        }

      if (!strcmp(argv[1], "init"))
        {
          return sf32_bt_control(1, 0) < 0;
        }

      if (!strcmp(argv[1], "status"))
        {
          return sf32_bt_control(0, 0) < 0;
        }

      if (!strcmp(argv[1], "off"))
        {
          return sf32_bt_control(3, 0) < 0;
        }

      if (!strcmp(argv[1], "stop"))
        {
          return sf32_bt_control(2, 0) < 0;
        }
    }

  if (argc == 3 && (!strcmp(argv[1], "adv") || !strcmp(argv[1], "scan")))
    {
      char *end;
      unsigned long ms = strtoul(argv[2], &end, 10);
      if (argv[2][0] >= '0' && argv[2][0] <= '9' && !*end &&
          ms >= 100 && ms <= 10000)
        {
          return sf32_bt_control(!strcmp(argv[1], "scan") ? 4 : 2, ms) < 0;
        }
    }

  puts("sfbt init | status | adv 100..10000 | stop | scan 100..10000 | off | hci | link 5..120 [0..15]");
  return 1;
}
