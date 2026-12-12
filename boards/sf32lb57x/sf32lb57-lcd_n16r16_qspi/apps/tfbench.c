/* SPDX-License-Identifier: Apache-2.0 */
/* Sequential VFAT and bounded HTTP streaming tests for the TF socket. */

#include <nuttx/config.h>
#include <nuttx/crc32.h>
#include <arch/board/sf57_tf.h>
#include <sys/mount.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef CONFIG_NETUTILS_WEBCLIENT
#  include <netutils/webclient.h>
#endif
#include "tfbench.h"

#define CHUNK    (16u * 1024u)
#define MIB      (1024u * 1024u)
#define TFILE    SF57_TF_DIR "/SF57BEN.TMP"

struct bench
{
  uint32_t generation;
  size_t length;
  size_t chunk;
  uint32_t expected;
  uint8_t *buffer;
  int fd;
#ifdef CONFIG_NETUTILS_WEBCLIENT
  const char *url;
  size_t received;
  size_t pending;
  uint32_t crc;
  struct webclient_context http;
#endif
};

static uint64_t time_us(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
}

static void report(const char *name, size_t bytes, uint64_t elapsed)
{
  uint64_t rate = elapsed ? (uint64_t)bytes * 1000000u / elapsed : 0;
  printf("TFBENCH %s bytes=%lu us=%" PRIu64 " Bps=%" PRIu64 "\n",
         name, (unsigned long)bytes, elapsed, rate);
}

/* NuttX crc32part takes the raw CRC register. Use standard CRC-32/ISO-HDLC
 * initial/final XORs for direct comparison with Python zlib.crc32.
 */

static int verify(struct bench *b, uint32_t crc)
{
  printf("TFBENCH crc32=%08" PRIx32 " expected=%08" PRIx32 "\n",
         crc, b->expected);
  return crc == b->expected ? 0 : -EBADMSG;
}

static int io_all(struct bench *b, bool writing, uint8_t *data, size_t n)
{
  while (n > 0)
    {
      if (!tfctl_unchanged(b->generation)) return -ENODEV;
      size_t ask = n < b->chunk ? n : b->chunk;
      ssize_t done = writing ? write(b->fd, data, ask) : read(b->fd, data, ask);
      if (done < 0 && errno == EINTR) continue;
      if (done <= 0) return done ? -errno : -EIO;
      data += done;
      n -= done;
    }

  return 0;
}

#ifdef CONFIG_NETUTILS_WEBCLIENT
static int http_header(const char *line, bool truncated, void *arg)
{
  struct bench *b = arg;
  return b->http.http_status == 200 && !truncated ? 0 : -EPROTO;
}

/* Coalesce short TCP fragments into sector-aligned writes. Retain at most
 * one 16 KiB input buffer and one 16 KiB output buffer regardless of size.
 */

static int http_body(char **buffer, int offset, int end, int *buflen, void *arg)
{
  struct bench *b = arg;
  if (b->http.http_status != 200 || offset < 0 || end < offset ||
      end > *buflen) return -EPROTO;

  size_t n = end - offset;
  uint8_t *src = (uint8_t *)*buffer + offset;
  if (n > b->length - b->received) return -EFBIG;
  b->received += n;

  if (b->fd < 0)
    {
      b->crc = crc32part(src, n, b->crc);
      return 0;
    }

  while (n > 0)
    {
      size_t available = CHUNK - b->pending;
      size_t copy = n < available ? n : available;
      memcpy(b->buffer + b->pending, src, copy);
      b->pending += copy;
      src += copy;
      n -= copy;
      if (b->pending == CHUNK)
        {
          int ret = io_all(b, true, b->buffer, CHUNK);
          if (ret < 0) return ret;
          b->pending = 0;
        }
    }

  return 0;
}

static int download(struct bench *b)
{
  webclient_set_defaults(&b->http);
  b->http.url = b->url;
  b->http.buffer = (char *)b->buffer + CHUNK;
  b->http.buflen = CHUNK;
  b->http.timeout_sec = 15;
  b->http.header_callback = http_header;
  b->http.header_callback_arg = b;
  b->http.sink_callback = http_body;
  b->http.sink_callback_arg = b;
  b->crc = UINT32_MAX;
  int ret = webclient_perform(&b->http);
  if (ret >= 0 && b->http.http_status != 200) ret = -EPROTO;
  if (ret >= 0 && b->received != b->length) ret = -EIO;
  if (ret < 0)
    {
      printf("TFBENCH HTTP status=%u received=%lu ret=%d\n",
             b->http.http_status, (unsigned long)b->received, ret);
      return ret;
    }

  return b->pending ? io_all(b, true, b->buffer, b->pending) : 0;
}
#endif

static int save(struct bench *b, bool *created)
{
  const char *label = "write";
  uint64_t start = time_us();
  int ret;

  b->fd = open(TFILE, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (b->fd < 0) return -errno;
  *created = true;
#ifdef CONFIG_NETUTILS_WEBCLIENT
  if (b->url)
    {
      label = "http_to_tf";
      ret = download(b);
    }
  else
#endif
    {
      ret = io_all(b, true, b->buffer, b->length);
    }

  if (ret == 0 && fsync(b->fd) < 0) ret = -errno;
  if (close(b->fd) < 0 && !ret) ret = -errno;
  b->fd = -1;
  if (!ret) report(label, b->length, time_us() - start);
  return ret;
}

static int readback(struct bench *b)
{
  uint32_t crc = UINT32_MAX;
  size_t offset = 0;
  int ret = 0;
  bool streamed = false;
#ifdef CONFIG_NETUTILS_WEBCLIENT
  streamed = b->url != NULL;
#endif
  /* For the local test, clear the entire staging area before the timed
   * read, then calculate CRC outside the timed region. The HTTP readback
   * instead checks one chunk at a time, after the download timer stops.
   */

  memset(b->buffer, 0, streamed ? CHUNK : b->length);
  uint64_t start = time_us();
  b->fd = open(TFILE, O_RDONLY);
  if (b->fd < 0) return -errno;
  while (offset < b->length)
    {
      size_t n = b->length - offset;
      if (n > b->chunk) n = b->chunk;
      uint8_t *ptr = b->buffer + (streamed ? 0 : offset);
      ret = io_all(b, false, ptr, n);
      if (ret < 0) break;
      if (streamed) crc = crc32part(ptr, n, crc);
      offset += n;
    }

  uint8_t extra;
  if (!ret && read(b->fd, &extra, 1) != 0) ret = -EIO;
  if (close(b->fd) < 0 && !ret) ret = -errno;
  b->fd = -1;
  if (ret < 0) return ret;
  if (!streamed)
    {
      report("read", b->length, time_us() - start);
      crc = crc32part(b->buffer, b->length, crc);
    }

  return verify(b, ~crc);
}

static int file_test(struct bench *b)
{
  bool created = false;
  if (!tfctl_unchanged(b->generation)) return -ENODEV;
  int ret = tfctl_mount();
  if (ret < 0) return ret;

  ret = tfctl_unchanged(b->generation) ? save(b, &created) : -ENODEV;
  if (ret == 0)
    {
      if (umount(SF57_TF_DIR) < 0) return -errno;
      if (!tfctl_unchanged(b->generation)) return -ENODEV;
      ret = tfctl_mount();
      if (ret < 0) return ret;
      ret = tfctl_unchanged(b->generation) ? readback(b) : -ENODEV;
    }

  if (!tfctl_unchanged(b->generation)) ret = -ENODEV;
  else if (created && unlink(TFILE) < 0)
    {
      int err = errno;
      puts("TFBENCH cleanup failed " TFILE);
      if (!ret) ret = -err;
    }

  if (umount(SF57_TF_DIR) < 0) return -errno;
  if (!ret) puts("TFBENCH PASS fsync remount crc32 cleanup");
  return ret;
}

static int number(const char *s, int base, uint32_t *out)
{
  char *end;
  if (!*s || *s == '-' || *s == '+') return -EINVAL;
  errno = 0;
  unsigned long v = strtoul(s, &end, base);
  if (errno || *end || v > UINT32_MAX) return -EINVAL;
  *out = v;
  return 0;
}

int tfbench_run(int argc, char **argv, uint32_t generation)
{
  struct bench b = {.fd = -1, .generation = generation,
                    .chunk = CHUNK};
  uint32_t n = 2;
  int ret;
  if (!strcmp(argv[1], "bench"))
    {
      uint32_t kib = CONFIG_MMCSD_MULTIBLOCK_LIMIT >= 64 ? 32 : 16;
      if (argc > 4 || (argc >= 3 && number(argv[2], 10, &n) < 0) ||
          (argc == 4 && number(argv[3], 10, &kib) < 0) ||
          !n || n > 4 || (kib != 16 && kib != 32)) return -EINVAL;
      b.chunk = kib * 1024u;
      b.length = n * MIB;
      printf("TFBENCH chunk=%lu KiB\n", (unsigned long)kib);
      b.buffer = malloc(b.length);
      if (!b.buffer) return -ENOMEM;
      uint32_t x = (uint32_t)time_us() | 1u;
      for (size_t i = 0; i < b.length; i += sizeof(x))
        {
          x ^= x << 13;
          x ^= x >> 17;
          x ^= x << 5;
          memcpy(b.buffer + i, &x, sizeof(x));
        }

      b.expected = ~crc32part(b.buffer, b.length, UINT32_MAX);
      ret = file_test(&b);
    }
#ifdef CONFIG_NETUTILS_WEBCLIENT
  else if (argc == 5 && !strncmp(argv[2], "http://", 7) &&
           !number(argv[3], 10, &n) && n && n <= 16u * MIB &&
           strlen(argv[4]) == 8 && !number(argv[4], 16, &b.expected))
    {
      b.length = n;
      b.url = argv[2];
      b.buffer = malloc(2 * CHUNK);
      if (!b.buffer) return -ENOMEM;
      if (!strcmp(argv[1], "net"))
        {
          uint64_t start = time_us();
          ret = download(&b);
          uint64_t elapsed = time_us() - start;
          if (!ret) ret = verify(&b, ~b.crc);
          if (!ret)
            {
              report("http_only", b.length, elapsed);
              puts("TFBENCH PASS HTTP crc32");
            }
        }
      else
        {
          ret = file_test(&b);
        }
    }
#endif
  else return -EINVAL;

  free(b.buffer);
  return ret;
}
