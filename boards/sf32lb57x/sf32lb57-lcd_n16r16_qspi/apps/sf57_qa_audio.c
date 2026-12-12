/* SPDX-License-Identifier: Apache-2.0 */
/* SF57 QuickApp PCM workers. The LCD board has two PDM channels and a
 * mono DAC. Keep NOR I/O outside the DMA interval, as in audioctl.
 */

#include <nuttx/config.h>
#include <nuttx/audio/audio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sf57_qa_audio.h"

#define RATE       16000u
#define MAX_MS     60000u
#define MAX_BYTES  (MAX_MS * (RATE / 1000) * 2u)
#define MAXBUF     8u
#define WAV_HEADER 44u
#define STAGING    "/data/.sf57-qa-tmp"
#define BACKUPS    "/data/.sf57-qa-bak"
#ifdef CONFIG_FEATURE_SYSTEM_STORAGE_PATH
#  define CACHE    CONFIG_FEATURE_SYSTEM_STORAGE_PATH "/cache/"
#else
#  define CACHE    "/data/quickapp/cache/"
#endif
#define STOP       1u
#define CANCEL     2u

struct paths_s
{
  char temp[sizeof(STAGING "/") + CONFIG_NAME_MAX];
  char backup[sizeof(BACKUPS "/") + CONFIG_NAME_MAX];
};

struct stream_s
{
  struct sf57_qa_audio_s *job;
  bool rx;
  bool reserved;
  bool registered;
  bool started;
  int fd;
  mqd_t mq;
  unsigned int count;
  unsigned int period;
  unsigned int total;
  unsigned int queued;
  unsigned int volume;
  unsigned int peak;
  unsigned int pending[MAXBUF];
  struct ap_buffer_s *buf[MAXBUF];
  uint8_t *pcm;
};

/* The non-session audio upper half broadcasts to every registered client.
 * Serialize QuickApp workers even when the UV pool has multiple threads.
 */

static bool g_busy;

bool sf57_qa_busy(void)
{
  return __atomic_load_n(&g_busy, __ATOMIC_ACQUIRE);
}

void sf57_qa_stop(struct sf57_qa_audio_s *job)
{
  if (job) __atomic_fetch_or(&job->control, STOP, __ATOMIC_RELEASE);
}

void sf57_qa_cancel(struct sf57_qa_audio_s *job)
{
  if (job) __atomic_fetch_or(&job->control, CANCEL, __ATOMIC_RELEASE);
}

static unsigned int control(struct stream_s *s)
{
  return __atomic_load_n(&s->job->control, __ATOMIC_ACQUIRE);
}

static int sample(const uint8_t *p)
{
  return (int16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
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

/* system.record always writes a canonical PCM WAV header. */

static void wav_header(uint8_t *h, unsigned int frames)
{
  memcpy(h, "RIFF", 4);
  put32(h + 4, frames * 2 + WAV_HEADER - 8);
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);
  put16(h + 20, 1);
  put16(h + 22, 1);
  put32(h + 24, RATE);
  put32(h + 28, RATE * 2);
  put16(h + 32, 2);
  put16(h + 34, 16);
  memcpy(h + 36, "data", 4);
  put32(h + 40, frames * 2);
}

static int transfer(struct stream_s *s, int fd, uint8_t *p, size_t bytes)
{
  while (bytes)
    {
      if (control(s) & (s->rx ? CANCEL : STOP | CANCEL)) return -ECANCELED;
      size_t count = bytes > 4096 ? 4096 : bytes;
      ssize_t n = s->rx ? write(fd, p, count) : read(fd, p, count);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0) return -errno;
      if (!n) return -EIO;
      p += n;
      bytes -= n;
    }

  return 0;
}

/* Packaged WAVs can include RIFF metadata and odd-sized, padded chunks.
 * Bound both the scan and the sample allocation before opening the DAC.
 */

static int read_header(struct stream_s *s, int fd)
{
  struct stat st;
  uint8_t h[18];
  bool format = false;
  if (fstat(fd, &st) < 0) return -errno;
  if (!S_ISREG(st.st_mode) || st.st_size <= (off_t)WAV_HEADER ||
      st.st_size > MAX_BYTES + 65536) return -EINVAL;
  int ret = transfer(s, fd, h, 12);
  if (ret < 0) return ret;
  if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4) ||
      get32(h + 4) != st.st_size - 8) return -EINVAL;

  uint32_t left = st.st_size - 12;
  for (unsigned int i = 0; i < 64 && left >= 8; i++)
    {
      ret = transfer(s, fd, h, 8);
      if (ret < 0) return ret;
      uint32_t size = get32(h + 4);
      left -= 8;
      if (size > left || size + (size & 1) > left) return -EINVAL;
      if (!memcmp(h, "fmt ", 4))
        {
          if (format || (size != 16 && size != 18)) return -EINVAL;
          ret = transfer(s, fd, h, size);
          if (ret < 0) return ret;
          if (sample(h) != 1 || sample(h + 2) != 1 || get32(h + 4) != RATE ||
              get32(h + 8) != RATE * 2 || sample(h + 12) != 2 ||
              sample(h + 14) != 16 || (size == 18 && sample(h + 16)))
            return -EINVAL;
          format = true;
        }
      else if (!memcmp(h, "data", 4))
        {
          if (!format || !size || (size & 1) || size > MAX_BYTES)
            return -EINVAL;
          s->total = size / 2;
          return 0;
        }
      else if (lseek(fd, size + (size & 1), SEEK_CUR) < 0) return -errno;
      left -= size + (size & 1);
    }

  return -EINVAL;
}

static int load_wav(struct stream_s *s, const char *path)
{
  int fd = open(path, O_RDONLY | O_NOFOLLOW);
  if (fd < 0) return -errno;
  int ret = read_header(s, fd);
  if (!ret)
    {
      s->pcm = malloc(s->total * 2);
      ret = s->pcm ? transfer(s, fd, s->pcm, s->total * 2) : -ENOMEM;
    }

  if (close(fd) < 0 && !ret) ret = -errno;
  return ret;
}

/* NuttX mountptrename can unlink an existing destination before invoking
 * LittleFS. Move the previous WAV aside first and recover an interrupted
 * swap on the next access to this package's recording.
 */

static int recover_wav(const char *path, const char *backup)
{
  struct stat st;
  if (stat(backup, &st) < 0) return errno == ENOENT ? 0 : -errno;
  if (!S_ISREG(st.st_mode)) return -EINVAL;
  if (stat(path, &st) == 0)
    {
      if (!S_ISREG(st.st_mode)) return -EINVAL;
      return unlink(backup) < 0 ? -errno : 0;
    }

  if (errno != ENOENT) return -errno;
  return rename(backup, path) < 0 ? -errno : 0;
}

static int save_wav(struct stream_s *s, const char *path,
                    const struct paths_s *paths)
{
  const char *temp = paths->temp;
  const char *backup = paths->backup;
  uint8_t header[WAV_HEADER];
  int ret;
  struct stat st;

  if (control(s) & CANCEL) return -ECANCELED;
  int fd = open(temp, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0600);
  if (fd < 0) return -errno;
  wav_header(header, s->job->frames);
  ret = transfer(s, fd, header, sizeof(header));
  if (!ret) ret = transfer(s, fd, s->pcm, s->job->frames * 2);
  if (!ret && fsync(fd) < 0) ret = -errno;
  if (close(fd) < 0 && !ret) ret = -errno;
  if (!ret && (control(s) & CANCEL)) ret = -ECANCELED;
  if (!ret)
    {
      bool previous = stat(path, &st) == 0;
      if (!previous && errno != ENOENT) ret = -errno;
      else if (previous && !S_ISREG(st.st_mode)) ret = -EINVAL;
      else if (previous && rename(path, backup) < 0) ret = -errno;
      else if (rename(temp, path) < 0)
        {
          ret = -errno;
          if (previous) rename(backup, path);
        }
      else if (previous) unlink(backup);
    }

  if (ret) unlink(temp);
  return ret;
}

static int prepare(struct stream_s *s)
{
  struct audio_caps_desc_s desc = {0};
  struct ap_buffer_info_s info = {0};
  unsigned int stride = s->rx ? 4 : 2;
  s->fd = open(s->rx ? "/dev/audio/pcm1" : "/dev/audio/pcm0", O_RDWR);
  if (s->fd < 0) return -errno;
  if (ioctl(s->fd, AUDIOIOC_RESERVE, 0) < 0) return -errno;
  s->reserved = true;
  desc.caps.ac_len = sizeof(desc.caps);
  desc.caps.ac_type = s->rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT;
  desc.caps.ac_subtype = AUDIO_FMT_PCM;
  desc.caps.ac_channels = stride / 2;
  desc.caps.ac_format.b[0] = AUDIO_SUBFMT_PCM_S16_LE;
  desc.caps.ac_controls.hw[0] = RATE;
  desc.caps.ac_controls.b[2] = 16;
  if (ioctl(s->fd, AUDIOIOC_CONFIGURE, (uintptr_t)&desc) < 0 ||
      ioctl(s->fd, AUDIOIOC_GETBUFFERINFO, (uintptr_t)&info) < 0)
    return -errno;
  if (info.nbuffers < 2 || info.nbuffers > MAXBUF || !info.buffer_size ||
      info.buffer_size > 8192 || info.buffer_size % stride) return -EINVAL;
  if (ioctl(s->fd, AUDIOIOC_REGISTERMQ, (uintptr_t)s->mq) < 0) return -errno;
  s->registered = true;
  s->count = info.nbuffers;
  s->period = info.buffer_size / stride;
  for (unsigned int i = 0; i < s->count; i++)
    {
      struct audio_buf_desc_s d = {0};
      struct ap_buffer_s *buf = NULL;
      d.numbytes = info.buffer_size;
      d.u.pbuffer = &buf;
      int ret = ioctl(s->fd, AUDIOIOC_ALLOCBUFFER, (uintptr_t)&d);
      if (ret < 0) return -errno;
      s->buf[i] = buf;
      if (ret != sizeof(d) || !buf) return -ENOMEM;
      if (!buf->samp || buf->nmaxbytes < info.buffer_size) return -EIO;
    }

  return 0;
}

static int enqueue(struct stream_s *s, unsigned int i)
{
  struct ap_buffer_s *buf = s->buf[i];
  struct audio_buf_desc_s d = {0};
  unsigned int n = s->total - s->queued;
  if (!n) return 0;
  if (n > s->period) n = s->period;
  if (!s->rx)
    {
      const uint8_t *p = s->pcm + 2 * s->queued;
      for (unsigned int k = 0; k < n; k++, p += 2)
        put16(buf->samp + 2 * k, sample(p) * (int)s->volume / 100);
    }

  buf->curbyte = 0;
  buf->nbytes = n * (s->rx ? 4 : 2);
  buf->flags = s->queued + n == s->total ? AUDIO_APB_FINAL : 0;
  d.u.buffer = buf;
  d.numbytes = buf->nbytes;
  if (ioctl(s->fd, AUDIOIOC_ENQUEUEBUFFER, (uintptr_t)&d) < 0) return -errno;
  s->pending[i] = n;
  s->queued += n;
  return 0;
}

static int dequeue(struct stream_s *s, struct ap_buffer_s *buf)
{
  for (unsigned int i = 0; i < s->count; i++)
    {
      if (s->buf[i] != buf) continue;
      unsigned int n = s->pending[i];
      if (!n || n > s->total - s->job->frames) return -EIO;
      if (s->rx)
        {
          if (buf->nbytes != n * 4) return -EIO;
          uint8_t *out = s->pcm + 2 * s->job->frames;
          const uint8_t *p = buf->samp;
          for (unsigned int k = 0; k < n; k++, p += 4)
            {
              int v = (sample(p) + sample(p + 2)) / 2;
              unsigned int peak = abs(v);
              if (peak > s->peak) s->peak = peak;
              put16(out + 2 * k, v);
            }
        }

      s->pending[i] = 0;
      s->job->frames += n;
      return enqueue(s, i);
    }

  return -EIO;
}

static uint32_t millis(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int run(struct stream_s *s)
{
  for (unsigned int i = 0; i < s->count; i++)
    {
      int ret = enqueue(s, i);
      if (ret < 0) return ret;
    }

  if (control(s)) return -ECANCELED;
  if (ioctl(s->fd, AUDIOIOC_START, 0) < 0) return -errno;
  s->started = true;
  uint32_t start = millis();
  uint32_t last = start;
  for (;;)
    {
      struct timespec timeout;
      struct audio_msg_s msg;
      unsigned int flags = control(s);
      if (flags)
        return s->rx && !(flags & CANCEL) && s->job->frames ? 0 : -ECANCELED;

      uint32_t now = millis();
      if (now - last > 2000 ||
          now - start > s->total / (RATE / 1000) + 3000) return -ETIMEDOUT;
      if (clock_gettime(CLOCK_REALTIME, &timeout) < 0) return -errno;
      timeout.tv_nsec += 50000000;
      if (timeout.tv_nsec >= 1000000000)
        {
          timeout.tv_sec++;
          timeout.tv_nsec -= 1000000000;
        }

      ssize_t n = mq_timedreceive(s->mq, (char *)&msg, sizeof(msg),
                                  NULL, &timeout);
      if (n < 0 && (errno == EINTR || errno == ETIMEDOUT)) continue;
      if (n < 0) return -errno;
      if (n != sizeof(msg)) return -EIO;

      /* A DMA/shutdown error can arrive after the final DEQUEUE. */

      if (msg.msg_id == AUDIO_MSG_COMPLETE)
        return s->job->frames == s->total ? 0 : -EIO;
      if (msg.msg_id == AUDIO_MSG_UNDERRUN) return -EPIPE;
      if (msg.msg_id == AUDIO_MSG_IOERR && msg.u.data && msg.u.data <= 4095)
        return -(int)msg.u.data;
      if (msg.msg_id != AUDIO_MSG_DEQUEUE) return -EIO;
      int ret = dequeue(s, msg.u.ptr);
      if (ret < 0) return ret;
      last = now;
    }
}

static int process(struct stream_s *s)
{
  struct mq_attr attr = {0};
  char name[32];
  attr.mq_maxmsg = MAXBUF + 8;
  attr.mq_msgsize = sizeof(struct audio_msg_s);
  snprintf(name, sizeof(name), "/sf57qa%lu", (unsigned long)getpid());
  s->mq = mq_open(name, O_CREAT | O_EXCL | O_RDWR, 0600, &attr);
  if (s->mq < 0) return -errno;
  int ret = mq_unlink(name) < 0 ? -errno : prepare(s);
  if (!ret) ret = run(s);

  /* STOP and RELEASE synchronously drain the lower half, including APBs
   * queued before a failed START. Keep the queue and buffers alive until
   * then, even when the JS caller has cancelled the operation.
   */

  if (s->started && ioctl(s->fd, AUDIOIOC_STOP, 0) < 0 && !ret) ret = -errno;
  if (s->reserved && ioctl(s->fd, AUDIOIOC_RELEASE, 0) < 0 && !ret)
    ret = -errno;
  if (s->registered &&
      ioctl(s->fd, AUDIOIOC_UNREGISTERMQ, (uintptr_t)s->mq) < 0 && !ret)
    ret = -errno;
  for (unsigned int i = 0; i < s->count; i++)
    {
      struct audio_buf_desc_s d = {0};
      if (!s->buf[i]) continue;
      d.u.buffer = s->buf[i];
      if (ioctl(s->fd, AUDIOIOC_FREEBUFFER, (uintptr_t)&d) < 0 && !ret)
        ret = -errno;
    }

  if (s->fd >= 0 && close(s->fd) < 0 && !ret) ret = -errno;
  if (mq_close(s->mq) < 0 && !ret) ret = -errno;
  return ret;
}

/* app_file_path handles package isolation. Never stage files alongside
 * arbitrary user files in internal://cache, or alter them on playback.
 */

static bool valid_path(const char *path)
{
  if (!path || strlen(path) >= CONFIG_PATH_MAX || strchr(path, '\\') ||
      (strncmp(path, "/data/", 6) && strncmp(path, "/etc/data/", 10)))
    return false;

  for (const char *p = path + 1; ; )
    {
      size_t n = strcspn(p, "/");
      if (!n || n > CONFIG_NAME_MAX || (n == 1 && *p == '.') ||
          (n == 2 && !strncmp(p, "..", 2))) return false;
      if (!p[n]) return n > 4 && !strcmp(p + n - 4, ".wav");
      p += n + 1;
    }
}

static int recording_paths(const char *path, bool rx, struct paths_s *paths)
{
  if (strncmp(path, CACHE, sizeof(CACHE) - 1)) return rx ? -EINVAL : 0;
  const char *pkg = path + sizeof(CACHE) - 1;
  const char *end = strchr(pkg, '/');
  if (!end || strcmp(end, "/record.wav")) return rx ? -EINVAL : 0;
  int n = end - pkg;
  snprintf(paths->backup, sizeof(paths->backup), BACKUPS "/%.*s", n, pkg);
  if (rx)
    {
      snprintf(paths->temp, sizeof(paths->temp), STAGING "/%.*s", n, pkg);
      if (mkdir(STAGING, 0700) < 0 && errno != EEXIST) return -errno;
      if (mkdir(BACKUPS, 0700) < 0 && errno != EEXIST) return -errno;
      if (unlink(paths->temp) < 0 && errno != ENOENT) return -errno;
    }

  return recover_wav(path, paths->backup);
}

static int execute(struct stream_s *s, const char *path)
{
  struct statfs fs;
  struct paths_s paths;
  if (!s->job || !valid_path(path)) return -EINVAL;
  if (__atomic_test_and_set(&g_busy, __ATOMIC_ACQUIRE)) return -EBUSY;

  int ret = 0;
  s->job->frames = 0;
  if (control(s)) ret = -ECANCELED;
  else if (!strncmp(path, "/data/", 6))
    {
      if (statfs("/data", &fs) < 0) ret = -errno;
      else if (fs.f_type != LITTLEFS_SUPER_MAGIC) ret = -ENODEV;
      else ret = recording_paths(path, s->rx, &paths);
    }
  else if (s->rx) ret = -EINVAL;
  if (!ret && s->rx)
    {
      size_t bytes = s->total * 2;
      if (fs.f_bavail <= 2 ||
          (uint64_t)(fs.f_bavail - 2) * fs.f_bsize < bytes + WAV_HEADER)
        ret = -ENOSPC;
      else if (!(s->pcm = malloc(bytes))) ret = -ENOMEM;
    }

  if (!ret && !s->rx) ret = load_wav(s, path);
  if (!ret) ret = process(s);
  if (!ret && s->rx) ret = save_wav(s, path, &paths);
  free(s->pcm);
  __atomic_clear(&g_busy, __ATOMIC_RELEASE);
  printf("sf57-qa-audio: %s frames=%u mic_peak=%u result=%d\n",
         s->rx ? "record" : "play", s->job->frames, s->peak, ret);
  return ret;
}

int sf57_qa_record(struct sf57_qa_audio_s *job, const char *path,
                   unsigned int duration_ms)
{
  if (!duration_ms || duration_ms > MAX_MS) return -EINVAL;
  struct stream_s s = {.job = job, .fd = -1, .rx = true,
                       .total = duration_ms * (RATE / 1000)};
  return execute(&s, path);
}

int sf57_qa_play(struct sf57_qa_audio_s *job, const char *path,
                 unsigned int volume)
{
  if (volume > 100) return -EINVAL;
  struct stream_s s = {.job = job, .fd = -1, .volume = volume};
  return execute(&s, path);
}
