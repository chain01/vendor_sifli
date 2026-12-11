/* SPDX-License-Identifier: Apache-2.0 */

/****************************************************************************
 * apps/usbrx.c
 *
 * Read a few bytes from the USB CDC-ACM serial device and print them, so the
 * host-to-device direction can be verified from the NSH console.
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, FAR char *argv[])
{
  static char buf[257];
  int count = (argc > 1) ? atoi(argv[1]) : 32;
  int timeout_ms = (argc > 2) ? atoi(argv[2]) : 8000;
  struct pollfd pfd;
  int fd;
  int ret;
  ssize_t nread = 0;

  if (count <= 0 || count > 256)
    {
      count = 32;
    }

  fd = open("/dev/ttyACM0", O_RDONLY | O_NONBLOCK);
  if (fd < 0)
    {
      printf("usbrx: open failed: %d\n", errno);
      return 1;
    }

  pfd.fd = fd;
  pfd.events = POLLIN;

  while (nread < count)
    {
      ret = poll(&pfd, 1, timeout_ms);
      if (ret <= 0)
        {
          break;
        }

      ssize_t r = read(fd, buf + nread, count - nread);
      if (r > 0)
        {
          nread += r;
        }
      else if (r < 0 && errno != EAGAIN)
        {
          printf("usbrx: read failed: %d\n", errno);
          break;
        }
    }

  close(fd);
  buf[nread] = '\0';

  printf("usbrx: %ld bytes\n", (long)nread);
  if (nread > 0)
    {
      printf("usbrx ascii: %s\n", buf);
      printf("usbrx hex  :");
      for (ssize_t i = 0; i < nread; i++)
        {
          printf(" %02x", (unsigned char)buf[i]);
        }

      printf("\n");
    }

  return 0;
}
