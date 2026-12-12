/* SPDX-License-Identifier: Apache-2.0 */
/* Local HTTP fixture for the media and benchmark demos. No filesystem
 * access, no external connections and no dependence on Wi-Fi association.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void serve(int fd)
{
  static const char request[] = "GET /sf57 HTTP/1.";
  static const char response[] =
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 7\r\n"
    "Connection: close\r\n\r\nSF57_OK";
  struct timeval timeout = {2, 0};
  char buf[1024];
  size_t n = 0;

  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)))
    return;

  while (n < sizeof(buf) - 1)
    {
      ssize_t r = recv(fd, buf + n, sizeof(buf) - n - 1, 0);
      if (r <= 0) return;
      n += r;
      buf[n] = '\0';
      if (strstr(buf, "\r\n\r\n")) break;
    }

  if (strncmp(buf, request, sizeof(request) - 1) || !strstr(buf, "\r\n\r\n"))
    return;

  for (size_t off = 0; off < sizeof(response) - 1; )
    {
      ssize_t r = send(fd, response + off, sizeof(response) - 1 - off, 0);
      if (r <= 0) return;
      off += r;
    }
}

int main(int argc, char **argv)
{
  struct sockaddr_in addr = {0};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(18080);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int server = socket(AF_INET, SOCK_STREAM, 0);
  if (server < 0) return 1;
  if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
      listen(server, 2) == 0)
    {
      for (;;)
        {
          int fd = accept(server, NULL, NULL);
          if (fd < 0)
            {
              if (errno == EINTR) continue;
              break;
            }
          serve(fd);
          close(fd);
        }
    }

  printf("qaloop stopped, errno=%d\n", errno);
  close(server);
  return 1;
}
