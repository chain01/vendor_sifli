/* SPDX-License-Identifier: Apache-2.0 */

/* SF57 PCM diagnostics. Only the explicit record command writes samples. */

#include <nuttx/config.h>
#include <nuttx/audio/audio.h>
#include <nuttx/mutex.h>
#ifdef CONFIG_SF57_LCD_AUDIO
#  include <arch/board/sf57_layout.h>
#else
#  include <arch/board/sf57_epd_layout.h>
#endif
#if defined(CONFIG_SF57_SDCARD) && defined(CONFIG_FS_FAT)
#  include <arch/board/sf57_tf.h>
#  define AUDIOCTL_TF 1
#endif
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SPEAKER "/dev/audio/pcm0"
#define MICS    "/dev/audio/pcm1"
#define RATE    16000u
#define MAXBUF  8
#define MAXSIZE 8192u
#define FADE    (RATE / 100)
#define WAV_HEADER 44u
#define TF_BATCH   (16u * 1024u)

enum command_e { STATUS, TONE, MIC, RECORD, PLAY, LOOP };

struct level_s
{
  uint64_t squares;
  int64_t sine;
  int64_t cosine;
  uint32_t peak;
  uint32_t nonzero;
};

struct stream_s
{
  int fd;
  bool reserved;
  bool registered;
  bool started;
  unsigned count;
  unsigned frames;
  struct ap_buffer_s *buf[MAXBUF];
  unsigned pending[MAXBUF];
  uint32_t queued;
  uint32_t done;
};

struct job_s
{
  enum command_e cmd;
  int file;
  bool removable;
  uint32_t generation;
  mqd_t mq;
  uint32_t total;
  unsigned rate;
  unsigned hz;
  unsigned volume;
  unsigned channels;
  uint8_t *stereo;
  uint8_t *recording;
  size_t used;
  struct stream_s rx;
  struct stream_s tx;
  struct level_s level[3][2];
};

/* The non-session audio upper half broadcasts to every registered client. */

static mutex_t g_lock = NXMUTEX_INITIALIZER;

static uint16_t get16(const uint8_t *p)
{
  return p[0] | (p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
  return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static void put16(uint8_t *p, uint16_t v)
{
  p[0] = v;
  p[1] = v >> 8;
}

static void put32(uint8_t *p, uint32_t v)
{
  put16(p, v);
  put16(p + 2, v >> 16);
}

static bool same_card(struct job_s *j)
{
#ifdef AUDIOCTL_TF
  if (j->removable)
    {
      struct sf57_tf_status_s s;
      sf57_tf_status(&s);
      return s.ready && s.present && !s.probing && s.changes == j->generation;
    }
#else
  (void)j;
#endif
  return true;
}

/* NOR erase stalls interrupts. Capture to PSRAM and save only after the
 * microphone DMA is stopped. Leave two erase blocks for LittleFS metadata.
 * For TF, reserve just one 32-sector batch, including the first WAV header.
 */

static int reserve_recording(struct job_s *j)
{
  struct statfs fs;
  size_t bytes = j->removable ? TF_BATCH : j->total * 4 + WAV_HEADER;
  if (!j->removable)
    {
      if (bytes > SF57_FS_SIZE - 2 * 4096) return -EFBIG;
      if (statfs("/data", &fs) < 0) return -errno;
      if (fs.f_type != LITTLEFS_SUPER_MAGIC) return -ENODEV;
      if (fs.f_bavail <= 2 || (uint64_t)(fs.f_bavail - 2) * fs.f_bsize < bytes)
        return -ENOSPC;
    }

  j->recording = malloc(bytes);
  return j->recording ? 0 : -ENOMEM;
}

/* The TF volume must already be mounted by the user. Do not create a
 * pseudo-filesystem entry at the mount point when the card is absent.
 */

static int open_wav(struct job_s *j, const char *path)
{
  int flags = j->cmd == RECORD ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY;
#ifdef AUDIOCTL_TF
  if (j->removable)
    {
      struct sf57_tf_status_s s;
      struct statfs fs;
      sf57_tf_status(&s);
      if (!s.ready || !s.present || s.probing) return -ENODEV;
      j->generation = s.changes;
      if (statfs(SF57_TF_DIR, &fs) < 0) return -errno;
      if (fs.f_type != MSDOS_SUPER_MAGIC || !same_card(j)) return -ENODEV;
    }
#endif
  j->file = open(path, flags | O_NOFOLLOW, 0600);
  if (j->file < 0) return -errno;
  return same_card(j) ? 0 : -ENODEV;
}

static int file_io(struct job_s *j, uint8_t *p, size_t bytes, bool writing)
{
  while (bytes)
    {
      if (!same_card(j)) return -ENODEV;
      ssize_t n = writing ? write(j->file, p, bytes) : read(j->file, p, bytes);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0) return -errno;
      if (n == 0) return -EIO;
      p += n;
      bytes -= n;
    }

  return 0;
}

static bool supported(uint32_t rate)
{
  return rate == 8000 || rate == 16000 || rate == 32000 || rate == 48000;
}

static void make_header(struct job_s *j)
{
  uint8_t *h = j->recording;
  memcpy(h, "RIFF", 4);
  put32(h + 4, 36 + j->total * 4);
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);
  put16(h + 20, 1);
  put16(h + 22, 2);
  put32(h + 24, j->rate);
  put32(h + 28, j->rate * 4);
  put16(h + 32, 4);
  put16(h + 34, 16);
  memcpy(h + 36, "data", 4);
  put32(h + 40, j->total * 4);
  j->used = WAV_HEADER;
}

static int read_header(struct job_s *j)
{
  struct stat st;
  uint8_t h[18];
  uint32_t left;
  int ret;

  if (fstat(j->file, &st) < 0) return -errno;
  if (!S_ISREG(st.st_mode) || st.st_size < (int)WAV_HEADER ||
      st.st_size > 300 * 48000 * 4 + 1048576) return -EINVAL;
  ret = file_io(j, h, 12, false);
  if (ret < 0) return ret;
  if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4) ||
      get32(h + 4) != (uint32_t)st.st_size - 8) return -EINVAL;
  left = st.st_size - 12;

  /* Skip metadata including RIFF padding, never stepping outside RIFF. */

  for (int i = 0; i < 64 && left >= 8; i++)
    {
      ret = file_io(j, h, 8, false);
      if (ret < 0) return ret;
      uint32_t size = get32(h + 4);
      left -= 8;
      if (size > left || size + (size & 1) > left) return -EINVAL;
      if (!memcmp(h, "fmt ", 4))
        {
          if (j->channels || (size != 16 && size != 18)) return -EINVAL;
          ret = file_io(j, h, size, false);
          if (ret < 0) return ret;
          j->channels = get16(h + 2);
          j->rate = get32(h + 4);
          if (get16(h) != 1 || (j->channels != 1 && j->channels != 2) ||
              !supported(j->rate) || get32(h + 8) != j->rate * 2 * j->channels ||
              get16(h + 12) != j->channels * 2 || get16(h + 14) != 16 ||
              (size == 18 && get16(h + 16))) return -EINVAL;
        }
      else if (!memcmp(h, "data", 4))
        {
          if (!size || !j->channels || size % (2 * j->channels)) return -EINVAL;
          j->total = size / (2 * j->channels);
          return j->total <= 300 * j->rate ? 0 : -EFBIG;
        }
      else if (!same_card(j)) return -ENODEV;
      else if (lseek(j->file, size + (size & 1), SEEK_CUR) < 0)
        {
          return -errno;
        }

      left -= size + (size & 1);
    }

  return -EINVAL;
}

/* Interpolated quarter sine, Q15. No floating point or libm required. */

static int sine(unsigned phase)
{
  static const int16_t table[17] =
    {
      0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170,
      25329, 27245, 28898, 30273, 31356, 32137, 32609, 32767
    };
  unsigned p = phase % (RATE / 2);
  if (p > RATE / 4) p = RATE / 2 - p;
  unsigned i = p / (RATE / 64);
  int v = table[i];
  if (i < 16)
    v += (table[i + 1] - v) * (int)(p % (RATE / 64)) / (int)(RATE / 64);
  return phase >= RATE / 2 ? -v : v;
}

static int fill_output(struct job_s *j, uint8_t *buf, unsigned n)
{
  uint32_t start = j->tx.queued;
  uint32_t end = j->total;
  if (j->cmd == PLAY)
    {
      uint8_t *src = j->stereo ? j->stereo : buf;
      int ret = file_io(j, src, 2 * n * j->channels, false);
      if (ret < 0) return ret;
      for (unsigned i = 0; i < n; i++, src += 2 * j->channels)
        {
          int v = (int16_t)get16(src);
          if (j->stereo) v = (v + (int16_t)get16(src + 2)) / 2;
          put16(buf + i * 2, v * (int)j->volume / 100);
        }

      return 0;
    }

  /* loop leaves half a second of silence at each end. */

  unsigned lead = j->cmd == LOOP ? RATE / 2 : 0;
  end -= lead;
  unsigned phase = (uint64_t)start * j->hz % RATE;
  for (unsigned i = 0; i < n; i++, start++, phase = (phase + j->hz) % RATE)
    {
      int v = 0;
      if (start >= lead && start < end)
        {
          v = sine(phase) * (int)j->volume / 100;
          if (start - lead < FADE) v = v * (int)(start - lead) / (int)FADE;
          if (end - 1 - start < FADE) v = v * (int)(end - 1 - start) / (int)FADE;
        }

      put16(buf + i * 2, v);
    }

  return 0;
}

static int append_recording(struct job_s *j, const uint8_t *buf, size_t bytes)
{
  if (!j->removable)
    {
      memcpy(j->recording + j->used, buf, bytes);
      j->used += bytes;
      return 0;
    }

  /* Check every captured period, even when no card I/O is due. The WAV
   * header shifts the split point inside the APB by 44 bytes.
   */

  if (!same_card(j)) return -ENODEV;
  while (bytes)
    {
      size_t n = TF_BATCH - j->used;
      if (n > bytes) n = bytes;
      memcpy(j->recording + j->used, buf, n);
      j->used += n;
      bytes -= n;
      buf += n;
      if (j->used == TF_BATCH)
        {
          int ret = file_io(j, j->recording, TF_BATCH, true);
          if (ret < 0) return ret;
          if (!same_card(j)) return -ENODEV;
          j->used = 0;
        }
    }

  return 0;
}

static int capture(struct job_s *j, uint8_t *buf, unsigned n)
{
  if (j->cmd == RECORD) return append_recording(j, buf, n * 4);
  for (unsigned i = 0; i < n; i++, buf += 4)
    {
      uint32_t pos = j->rx.done + i;
      unsigned part = 0;

      /* DAC startup is longer than the microphone warm-up. Keep 250 ms
       * guard intervals after both speaker transitions for clock skew,
       * settling and acoustic decay.
       */

      if (j->cmd == LOOP && pos >= RATE / 2)
        {
          if (pos < 3 * RATE / 4) continue;
          if (pos < 3 * RATE / 2) part = 1;
          else if (pos < 7 * RATE / 4) continue;
          else part = 2;
        }

      for (unsigned ch = 0; ch < 2; ch++)
        {
          struct level_s *l = &j->level[part][ch];
          int v = (int16_t)get16(buf + ch * 2);
          unsigned mag = abs(v);
          if (mag > l->peak) l->peak = mag;
          l->squares += mag * mag;
          l->nonzero += mag != 0;
          if (j->cmd == LOOP)
            {
              /* Coherent 1 kHz bin for 16 samples/cycle. */

              l->sine += v * sine((pos & 15) * 1000);
              l->cosine += v * sine(((pos + 4) & 15) * 1000);
            }
        }
    }

  return 0;
}

static uint32_t root(uint64_t v)
{
  uint32_t r = 0;
  for (uint32_t b = 1u << 31; b; b >>= 1)
    if ((uint64_t)(r | b) * (r | b) <= v) r |= b;
  return r;
}

static void levels(struct job_s *j)
{
  static const char *const labels[] = {"before", "during", "after"};
  static const unsigned windows[] = { RATE / 2, 3 * RATE / 4, RATE / 4 };
  for (int p = 0; p < (j->cmd == LOOP ? 3 : 1); p++)
    {
      unsigned n = j->cmd == LOOP ? windows[p] : j->total;
      for (int c = 0; c < 2; c++)
        {
          struct level_s *l = &j->level[p][c];
          printf("%s %c samples=%u peak=%u rms=%u nonzero=%u",
                 j->cmd == LOOP ? labels[p] : "mic", c ? 'R' : 'L', n,
                 (unsigned)l->peak, (unsigned)root(l->squares / n),
                 (unsigned)l->nonzero);
          if (j->cmd == LOOP)
            {
              int64_t x = 2 * l->cosine / (32767 * n);
              int64_t y = 2 * l->sine / (32767 * n);
              printf(" amp1k=%u", (unsigned)root(x * x + y * y));
            }

          putchar('\n');
        }
    }
}

static int prepare(struct job_s *j, struct stream_s *s)
{
  bool rx = s == &j->rx;
  struct audio_caps_desc_s desc = {0};
  struct ap_buffer_info_s info = {0};
  unsigned stride = rx ? 4 : 2;
  int ret;

  s->fd = open(rx ? MICS : SPEAKER, O_RDWR);
  if (s->fd < 0) return -errno;
  if (ioctl(s->fd, AUDIOIOC_RESERVE, 0) < 0) return -errno;
  s->reserved = true;
  desc.caps.ac_len = sizeof(desc.caps);
  desc.caps.ac_type = rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT;
  desc.caps.ac_subtype = AUDIO_FMT_PCM;
  desc.caps.ac_channels = stride / 2;
  desc.caps.ac_format.b[0] = AUDIO_SUBFMT_PCM_S16_LE;
  desc.caps.ac_controls.hw[0] = j->rate;
  desc.caps.ac_controls.b[2] = 16;
  if (ioctl(s->fd, AUDIOIOC_CONFIGURE, (uintptr_t)&desc) < 0 ||
      ioctl(s->fd, AUDIOIOC_GETBUFFERINFO, (uintptr_t)&info) < 0)
    return -errno;
  if (info.nbuffers < 2 || info.nbuffers > MAXBUF ||
      !info.buffer_size || info.buffer_size > MAXSIZE ||
      info.buffer_size % stride) return -EINVAL;
  if (ioctl(s->fd, AUDIOIOC_REGISTERMQ, (uintptr_t)j->mq) < 0) return -errno;
  s->registered = true;
  s->count = info.nbuffers;
  s->frames = info.buffer_size / stride;
  for (unsigned i = 0; i < s->count; i++)
    {
      struct audio_buf_desc_s d = {0};
      struct ap_buffer_s *buf = NULL;
      d.numbytes = info.buffer_size;
      d.u.pbuffer = &buf;
      ret = ioctl(s->fd, AUDIOIOC_ALLOCBUFFER, (uintptr_t)&d);
      if (ret < 0) return -errno;
      if (ret != sizeof(d) || !buf) return -ENOMEM;
      s->buf[i] = buf;
      if (!buf->samp || buf->nmaxbytes < info.buffer_size) return -EIO;
    }

  if (!rx && j->channels == 2)
    {
      j->stereo = malloc(info.buffer_size * 2);
      if (!j->stereo) return -ENOMEM;
    }

  return 0;
}

static int enqueue(struct job_s *j, struct stream_s *s, unsigned i)
{
  struct ap_buffer_s *buf = s->buf[i];
  struct audio_buf_desc_s d = {0};
  bool rx = s == &j->rx;
  unsigned n = j->total - s->queued;
  if (!n) return 0;
  if (n > s->frames) n = s->frames;
  if (!rx)
    {
      int ret = fill_output(j, buf->samp, n);
      if (ret < 0) return ret;
    }

  buf->curbyte = 0;
  buf->nbytes = n * (rx ? 4 : 2);
  buf->flags = s->queued + n == j->total ? AUDIO_APB_FINAL : 0;
  d.u.buffer = buf;
  d.numbytes = buf->nbytes;
  if (ioctl(s->fd, AUDIOIOC_ENQUEUEBUFFER, (uintptr_t)&d) < 0) return -errno;
  s->pending[i] = n;
  s->queued += n;
  return 0;
}

static int dequeue(struct job_s *j, struct ap_buffer_s *buf)
{
  /* Check ownership before touching a pointer received through the queue.
   * The upper half clears TX nbytes when it returns a buffer.
   */

  for (unsigned dir = 0; dir < 2; dir++)
    {
      struct stream_s *s = dir ? &j->tx : &j->rx;
      for (unsigned i = 0; i < s->count; i++)
        {
          if (s->buf[i] != buf) continue;
          unsigned n = s->pending[i];
          if (!n) return -EIO;
          if (s == &j->rx)
            {
              if (buf->nbytes != n * 4) return -EIO;
              int ret = capture(j, buf->samp, n);
              if (ret < 0) return ret;
            }

          s->pending[i] = 0;
          s->done += n;
          return enqueue(j, s, i);
        }
    }

  return -EIO;
}

static uint32_t millis(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int run(struct job_s *j)
{
  struct stream_s *streams[] = { &j->rx, &j->tx };
  unsigned complete = 0;
  int ret;

  for (int k = 0; k < 2; k++)
    {
      struct stream_s *s = streams[k];
      for (unsigned i = 0; i < s->count; i++)
        {
          ret = enqueue(j, s, i);
          if (ret < 0) return ret;
        }
    }

  uint32_t start = millis();
  for (int k = 0; k < 2; k++)
    {
      struct stream_s *s = streams[k];
      if (s->fd < 0) continue;
      if (ioctl(s->fd, AUDIOIOC_START, 0) < 0) return -errno;
      s->started = true;
    }

  /* A final DMA or shutdown failure can arrive after the last DEQUEUE. */

  while (complete < (unsigned)j->rx.started + (unsigned)j->tx.started)
    {
      struct timespec timeout;
      struct audio_msg_s msg;
      if (millis() - start > j->total / (j->rate / 1000) + 3000)
        return -ETIMEDOUT;
      if (clock_gettime(CLOCK_REALTIME, &timeout) < 0) return -errno;
      timeout.tv_sec += 2;
      ssize_t n = mq_timedreceive(j->mq, (char *)&msg, sizeof(msg),
                                  NULL, &timeout);
      if (n < 0) return -errno;
      if (n != sizeof(msg)) return -EIO;
      if (msg.msg_id == AUDIO_MSG_COMPLETE)
        {
          /* Both streams share the queue. One may finish a little early. */

          if (++complete > (unsigned)(j->tx.done == j->total) +
                           (unsigned)(j->rx.done == j->total)) return -EIO;
          continue;
        }

      if (msg.msg_id == AUDIO_MSG_UNDERRUN) return -EPIPE;
      if (msg.msg_id == AUDIO_MSG_IOERR && msg.u.data && msg.u.data <= 4095)
        return -(int)msg.u.data;
      if (msg.msg_id != AUDIO_MSG_DEQUEUE) return -EIO;
      ret = dequeue(j, msg.u.ptr);
      if (ret < 0) return ret;
    }

  printf("audioctl: %u Hz S16_LE tx=%u rx=%u frames elapsed=%u ms\n",
         j->rate, (unsigned)j->tx.done, (unsigned)j->rx.done,
         (unsigned)(millis() - start));
  return 0;
}

static int release(struct job_s *j, struct stream_s *s, int ret)
{
  if (s->fd < 0) return ret;

  /* RELEASE synchronously cancels even buffers queued before a failed
   * START. Keep the MQ and all APBs alive until the lower half is idle.
   */

  if (s->started && ioctl(s->fd, AUDIOIOC_STOP, 0) < 0 && !ret) ret = -errno;
  if (s->reserved && ioctl(s->fd, AUDIOIOC_RELEASE, 0) < 0 && !ret) ret = -errno;
  if (s->registered &&
      ioctl(s->fd, AUDIOIOC_UNREGISTERMQ, (uintptr_t)j->mq) < 0 && !ret)
    ret = -errno;
  for (unsigned i = 0; i < s->count; i++)
    {
      struct audio_buf_desc_s d = {0};
      if (!s->buf[i]) continue;
      d.u.buffer = s->buf[i];
      if (ioctl(s->fd, AUDIOIOC_FREEBUFFER, (uintptr_t)&d) < 0 && !ret)
        ret = -errno;
    }

  if (close(s->fd) < 0 && !ret) ret = -errno;
  return ret;
}

static int status(const char *path)
{
  struct audio_caps_s caps = {0};
  struct ap_buffer_info_s info = {0};
  int fd = open(path, O_RDWR);
  int ret = 0;
  if (fd < 0) return -errno;
  caps.ac_len = sizeof(caps);
  caps.ac_type = AUDIO_TYPE_QUERY;
  if (ioctl(fd, AUDIOIOC_GETCAPS, (uintptr_t)&caps) < 0 ||
      ioctl(fd, AUDIOIOC_GETBUFFERINFO, (uintptr_t)&info) < 0) ret = -errno;
  else
    printf("%s type=0x%02x channels=%u formats=0x%04x buffers=%ux%u\n",
           path, caps.ac_controls.b[0], caps.ac_channels & 15,
           caps.ac_format.hw, (unsigned)info.nbuffers, (unsigned)info.buffer_size);
  close(fd);
  return ret;
}

static int execute(struct job_s *j, const char *path)
{
  struct mq_attr attr = {0};
  char name[32];
  int ret = 0;
  if (j->cmd == STATUS)
    {
      ret = status(SPEAKER);
      int rx = status(MICS);
      return ret < 0 ? ret : rx;
    }

  j->tx.fd = j->rx.fd = j->file = -1;
  attr.mq_maxmsg = 2 * MAXBUF + 8;
  attr.mq_msgsize = sizeof(struct audio_msg_s);
  snprintf(name, sizeof(name), "/sf57au%lu", (unsigned long)getpid());
  j->mq = mq_open(name, O_CREAT | O_EXCL | O_RDWR, 0600, &attr);
  if (j->mq < 0) return -errno;
  if (mq_unlink(name) < 0) ret = -errno;
  if (!ret && j->cmd == RECORD)
    {
      ret = reserve_recording(j);
      if (!ret) make_header(j);
    }
  if (!ret && path)
    {
      ret = open_wav(j, path);
      if (!ret && j->cmd == PLAY) ret = read_header(j);
    }

  if (!ret && (j->cmd == MIC || j->cmd == RECORD || j->cmd == LOOP))
    ret = prepare(j, &j->rx);
  if (!ret && (j->cmd == PLAY || j->cmd == TONE || j->cmd == LOOP))
    ret = prepare(j, &j->tx);
  if (!ret) ret = run(j);
  ret = release(j, &j->tx, ret);
  ret = release(j, &j->rx, ret);
  if (mq_close(j->mq) < 0 && !ret) ret = -errno;
  free(j->stereo);
  if (!ret && j->used) ret = file_io(j, j->recording, j->used, true);

  free(j->recording);
  if (j->file >= 0)
    {
      if (!ret && !same_card(j)) ret = -ENODEV;
      if (j->cmd == RECORD && !ret && fsync(j->file) < 0) ret = -errno;
      if (close(j->file) < 0 && !ret) ret = -errno;
      if (!ret && !same_card(j)) ret = -ENODEV;

      /* A removable path can refer to a different card by now. */

      if (j->cmd == RECORD && ret && (j->removable || unlink(path) < 0))
        printf("audioctl: incomplete file %s\n", path);
    }

  if (!ret && (j->cmd == MIC || j->cmd == LOOP)) levels(j);
  return ret;
}

static bool number(const char *arg, unsigned min, unsigned max, unsigned *value)
{
  char *end;
  if (*arg < '0' || *arg > '9') return false;
  unsigned long n = strtoul(arg, &end, 10);
  if (*end || n < min || n > max) return false;
  *value = n;
  return true;
}

static bool wav_path(struct job_s *j, const char *path)
{
  const char *prefix = "/data/";
#ifdef AUDIOCTL_TF
  j->removable = !strncmp(path, SF57_TF_DIR "/", sizeof(SF57_TF_DIR));
  if (j->removable) prefix = SF57_TF_DIR "/";
#else
  (void)j;
#endif
  size_t base = strlen(prefix);
  size_t n = strlen(path);
  return n > base + 4 && !strncmp(path, prefix, base) &&
         !strchr(path + base, '/') && !strchr(path + base, '\\') &&
         !strcmp(path + n - 4, ".wav");
}

int main(int argc, char **argv)
{
  struct job_s j = {0};
  const char *path = NULL;
  unsigned seconds = 3;
  int ret;
  j.rate = RATE;
  j.volume = 9;
  j.hz = 1000;
  if (argc == 2 && !strcmp(argv[1], "status")) j.cmd = STATUS;
  else if (argc == 2 && !strcmp(argv[1], "loop"))
    {
      j.cmd = LOOP;
      j.total = 2 * RATE;
    }
  else if (argc >= 2 && argc <= 5 && !strcmp(argv[1], "tone"))
    {
      unsigned ms = 1000;
      j.cmd = TONE;
      if ((argc > 2 && !number(argv[2], 50, 6000, &j.hz)) ||
          (argc > 3 && !number(argv[3], 20, 10000, &ms)) ||
          (argc > 4 && !number(argv[4], 1, 20, &j.volume))) goto usage;
      j.total = ms * (RATE / 1000);
    }
  else if (argc >= 2 && argc <= 3 && !strcmp(argv[1], "mic"))
    {
      j.cmd = MIC;
      if (argc == 3 && !number(argv[2], 1, 60, &seconds)) goto usage;
      j.total = seconds * RATE;
    }
  else if (argc >= 3 && argc <= 5 && wav_path(&j, argv[2]))
    {
      path = argv[2];
      if (!strcmp(argv[1], "record"))
        {
          j.cmd = RECORD;
          if (argc >= 4 && !number(argv[3], 1, 60, &seconds)) goto usage;
          if (argc == 5 && (!number(argv[4], 8000, 48000, &j.rate) ||
                           !supported(j.rate))) goto usage;
          j.total = seconds * j.rate;
        }
      else if (argc <= 4 && !strcmp(argv[1], "play"))
        {
          j.cmd = PLAY;
          j.volume = 50;
          if (argc == 4 && !number(argv[3], 1, 100, &j.volume)) goto usage;
        }
      else goto usage;
    }
  else goto usage;

  ret = nxmutex_trylock(&g_lock);
  if (!ret)
    {
      ret = execute(&j, path);
      nxmutex_unlock(&g_lock);
    }

  if (ret < 0)
    {
      printf("audioctl %s failed: %d (%s)\n", argv[1], ret, strerror(-ret));
      return EXIT_FAILURE;
    }

  return EXIT_SUCCESS;

usage:
  puts("audioctl status | loop | mic [seconds]\n"
       "audioctl tone [Hz [ms [percent]]]  (50..6000, 20..10000, 1..20)\n"
       "audioctl record /data/name.wav [seconds [Hz]]  (new file, 1..60 s)\n"
       "audioctl play /data/name.wav [percent]  (1..100)\n"
       "/data recording requires RAM and free space for the entire WAV.\n"
#ifdef AUDIOCTL_TF
       "Also accepts /mnt/tf/name.wav on a mounted TF card.\n"
#endif
       "WAV PCM16 at 8000, 16000, 32000 or 48000 Hz");
  return EXIT_FAILURE;
}
