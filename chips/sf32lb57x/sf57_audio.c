/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x PCM lower halves. Each worker owns its DMA channel from
 * acquisition through shutdown. Only a private, aligned SRAM ring is
 * exposed to the DMA controller. APBs can be in cacheable PSRAM.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/audio/audio.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/kthread.h>
#include <nuttx/semaphore.h>
#include <nuttx/signal.h>
#include <nuttx/spinlock.h>
#include <arch/chip/peripherals.h>

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <syslog.h>

#include "sf57_audio_hw.h"

#define PERIOD        1024u
#define BUFFERS       6u
#define WORK_PRIORITY 180
#define WORK_STACK    3072
#define DMA_TIMEOUT   MSEC2TICK(250)

struct stream_s
{
  struct audio_lowerhalf_s dev;
  bool rx;
  bool reserved;
  bool worker;
  bool final;
  bool failed;
  volatile bool stop;
  volatile bool paused;
  volatile int fault;
  volatile uint32_t periods;
  unsigned int power;
  unsigned int rate;
  sem_t wake;
  sem_t exited;
  struct ap_buffer_s *pending[BUFFERS];
  unsigned int head;
  unsigned int count;
  uint8_t ring[2][PERIOD] aligned_data(32);
};

static struct stream_s g_dac;
static struct stream_s g_mic;

static int audio_power(unsigned int pin, bool on)
{
#ifdef CONFIG_SF57_LCD_AUDIO
  return sf57_lcd_audio_power(pin, on);
#else
  return sf57_pinmux_set_output(pin, on);
#endif
}

/* No file operations, waiting or upper-half callbacks in DMA context. */

static void dma_irq(struct dma_chan_s *chan, void *arg, ssize_t length)
{
  struct stream_s *s = arg;
  if (length != PERIOD)
    {
      s->fault = -EIO;
    }

  s->periods++;
  nxsem_post(&s->wake);
}

static int enqueue(struct audio_lowerhalf_s *dev, struct ap_buffer_s *apb)
{
  struct stream_s *s = (struct stream_s *)dev;
  unsigned int len;
  irqstate_t flags;
  int ret = OK;

  if (!s->reserved || !s->rate || !apb || !apb->samp ||
      apb->nbytes > apb->nmaxbytes || apb->curbyte > apb->nbytes)
    {
      return -EINVAL;
    }

  len = apb->nbytes - apb->curbyte;
  if (s->rx && !apb->nbytes)
    {
      len = apb->nmaxbytes;
    }

  if (!len || len > PERIOD || len % (s->rx ? 4 : 2) ||
      (len != PERIOD && !(apb->flags & AUDIO_APB_FINAL)) ||
      (s->rx && apb->curbyte))
    {
      return -EINVAL;
    }

  apb_reference(apb);
  flags = enter_critical_section();
  if (s->stop || s->failed || s->final)
    {
      ret = -EPIPE;
    }
  else if (s->count == BUFFERS)
    {
      ret = -ENOMEM;
    }
  else
    {
      for (unsigned i = 0; i < s->count; i++)
        {
          if (s->pending[(s->head + i) % BUFFERS] == apb)
            {
              ret = -EBUSY;
              break;
            }
        }

      if (ret == OK)
        {
          s->final = (apb->flags & AUDIO_APB_FINAL) != 0;
          apb->flags &= ~AUDIO_APB_DEQUEUED;
          if (s->rx)
            {
              apb->nbytes = len;
            }

          s->pending[(s->head + s->count++) % BUFFERS] = apb;
        }
    }

  leave_critical_section(flags);
  if (ret < 0)
    {
      apb_free(apb);
    }

  return ret;
}

/* An APB stays on the queue while in flight. Only the worker, or the
 * caller after joining it, can remove buffers.
 */

static struct ap_buffer_s *peek(struct stream_s *s, unsigned int offset)
{
  irqstate_t flags = enter_critical_section();
  struct ap_buffer_s *p = offset < s->count ?
                         s->pending[(s->head + offset) % BUFFERS] : NULL;
  leave_critical_section(flags);
  return p;
}

static bool dequeue(struct stream_s *s, int error)
{
  irqstate_t flags = enter_critical_section();
  struct ap_buffer_s *p = s->pending[s->head];
  bool last = (p->flags & AUDIO_APB_FINAL) != 0;
  s->head = (s->head + 1) % BUFFERS;
  s->count--;
  leave_critical_section(flags);

  if (error && s->rx)
    {
      p->nbytes = 0;
    }

  p->curbyte = 0;
  s->dev.upper(s->dev.priv, AUDIO_CALLBACK_DEQUEUE, p, error);
  apb_free(p);
  return last;
}

static void flush(struct stream_s *s)
{
  while (peek(s, 0))
    {
      dequeue(s, ECANCELED);
    }
}

static int transfer(struct stream_s *s, struct dma_chan_s *chan)
{
  const uintptr_t base = (uintptr_t)s->ring;
  const uintptr_t fifo = s->rx ? sf57_pdm_fifo() : sf57_dac_fifo();
  const unsigned int drq = s->rx ? sf57_pdm_drq() : sf57_dac_drq();
  struct dma_config_s cfg =
    {
      .direction = s->rx ? DMA_DEV_TO_MEM : DMA_MEM_TO_DEV,
      .priority = 2,
      .src_width = 4,
      .dst_width = 4,
      .src_step = s->rx ? 0 : 4,
      .dst_step = s->rx ? 4 : 0,
      .src_drq = drq,
      .dst_drq = drq
    };
  bool staged[2] = {false, false};
  unsigned int inflight = 0;
  bool draining = false;
  uint32_t consumed = 0;
  unsigned int skip = (s->rate * 30u + 256000u - 1) / 256000u;
  clock_t started;
  int ret;

  ret = DMA_CONFIG(chan, &cfg);
  if (ret < 0)
    {
      return ret;
    }

  if (s->rx)
    {
      up_invalidate_dcache(base, base + sizeof(s->ring));
    }
  else
    {
      memset(s->ring, 0, sizeof(s->ring));
      up_clean_dcache(base, base + sizeof(s->ring));
    }

  ret = DMA_START_CYCLIC(chan, dma_irq, s, s->rx ? base : fifo,
                        s->rx ? fifo : base, sizeof(s->ring), PERIOD);
  if (ret < 0)
    {
      return ret;
    }

  if (s->rx)
    {
      sf57_pdm_enable();
    }
  else
    {
      sf57_dac_enable();
      ret = audio_power(s->power, true);
      if (ret < 0)
        {
          return ret;
        }
    }

  /* Discard microphone startup samples. Keep the DAC streaming silence
   * for the amplifier's full 120 ms startup interval.
   */

  started = clock_systime_ticks();
  while (!s->stop)
    {
      struct ap_buffer_s *apb;
      unsigned int i = consumed & 1;
      uintptr_t addr = (uintptr_t)s->ring[i];

      ret = nxsem_tickwait_uninterruptible(&s->wake, DMA_TIMEOUT);
      if (s->stop)
        {
          break;
        }

      if (ret < 0 || s->fault)
        {
          return ret < 0 ? ret : s->fault;
        }

      consumed++;
      if (s->periods != consumed)
        {
          return -EOVERFLOW;
        }

      /* 256 stereo frames per RX period. Discard the entire period
       * containing the 30 ms boundary, including at 8 kHz.
       */

      if (s->rx ? consumed <= skip :
          clock_systime_ticks() - started < MSEC2TICK(120) + 1)
        {
          continue;
        }

      if (s->rx)
        {
          if (s->paused)
            {
              continue;
            }

          apb = peek(s, 0);
          if (!apb)
            {
              return -EPIPE;
            }

          up_invalidate_dcache(addr, addr + PERIOD);
          memcpy(apb->samp, s->ring[i], apb->nbytes);
          if (s->periods != consumed)
            {
              return -EOVERFLOW;
            }

          if (dequeue(s, 0))
            {
              break;
            }
        }
      else
        {
          /* Return the APB only after its DMA half has played. Always
           * overwrite recycled halves with silence when paused/draining.
           */

          if (staged[i])
            {
              staged[i] = false;
              inflight--;
              if (dequeue(s, 0))
                {
                  break;
                }
            }

          if (s->periods != consumed || s->fault)
            {
              return s->fault ? s->fault : -EOVERFLOW;
            }

          memset(s->ring[i], 0, PERIOD);
          if (!s->paused && !draining)
            {
              apb = peek(s, inflight);
              if (!apb)
                {
                  return -EPIPE;
                }

              memcpy(s->ring[i], apb->samp + apb->curbyte,
                     apb->nbytes - apb->curbyte);
              staged[i] = true;
              inflight++;
              draining = (apb->flags & AUDIO_APB_FINAL) != 0;
            }

          up_clean_dcache(addr, addr + PERIOD);
          if (s->periods != consumed)
            {
              return -EOVERFLOW;
            }
        }
    }

  return OK;
}

static int run_stream(struct stream_s *s)
{
  struct dma_dev_s *dma = sf57_dma_get_device();
  struct dma_chan_s *chan = DMA_GET_CHAN(dma, s->rx ? 1 : 0);
  int ret = -ENODEV;
  int stopret;

  if (chan)
    {
      if (s->rx)
        {
          ret = audio_power(s->power, true);
          if (ret == OK)
            {
              ret = nxsig_usleep(11000);
            }

          if (ret == OK)
            {
              ret = sf57_pdm_prepare(s->rate);
            }
        }
      else
        {
          ret = sf57_dac_prepare(s->rate);
        }

      if (ret == OK && !s->stop)
        {
          ret = transfer(s, chan);
        }

      if (s->rx)
        {
          sf57_pdm_disable();
        }
      else
        {
          /* The last DMA word can still be in the DAC FIFO. */

          if (ret == OK)
            {
              nxsig_usleep(6000);
            }

          stopret = audio_power(s->power, false);
          if (ret == OK) ret = stopret;
          sf57_dac_disable();
        }

      stopret = DMA_STOP(chan);
      if (stopret < 0)
        {
          s->failed = true;
          ret = stopret;
        }
      else if (ret == OK && s->fault)
        {
          /* A late transfer error can arrive during FIFO drain. */

          ret = s->fault;
        }

      DMA_PUT_CHAN(dma, chan);
      if (s->rx)
        {
          sf57_pdm_shutdown();
          stopret = audio_power(s->power, false);
          if (ret == OK) ret = stopret;
        }
      else
        {
          sf57_dac_shutdown();
          nxsig_usleep(81000);
        }
    }

  s->stop = true;
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 audio %s error=%d periods=%lu\n",
             s->rx ? "rx" : "tx", ret, (unsigned long)s->periods);
      s->dev.upper(s->dev.priv, AUDIO_CALLBACK_IOERR, NULL, -ret);
    }

  flush(s);
  s->dev.upper(s->dev.priv, AUDIO_CALLBACK_COMPLETE, NULL, 0);
  nxsem_post(&s->exited);
  return OK;
}

static int play_worker(int argc, char **argv)
{
  return run_stream(&g_dac);
}

static int record_worker(int argc, char **argv)
{
  return run_stream(&g_mic);
}

static int start(struct audio_lowerhalf_s *dev)
{
  struct stream_s *s = (struct stream_s *)dev;
  int pid;

  if (s->worker || !s->reserved || !s->rate || !peek(s, 0))
    {
      return -EINVAL;
    }

  while (nxsem_trywait(&s->wake) == OK)
    {
    }

  s->fault = 0;
  s->periods = 0;
  s->stop = false;
  s->paused = false;
  pid = kthread_create(s->rx ? "pdm1" : "dac1", WORK_PRIORITY, WORK_STACK,
                       s->rx ? record_worker : play_worker, NULL);
  if (pid < 0)
    {
      return pid;
    }

  s->worker = true;
  return OK;
}

static int stop(struct audio_lowerhalf_s *dev)
{
  struct stream_s *s = (struct stream_s *)dev;
  int ret;

  s->stop = true;
  if (s->worker)
    {
      nxsem_post(&s->wake);
      ret = nxsem_wait_uninterruptible(&s->exited);
      if (ret < 0)
        {
          return ret;
        }

      s->worker = false;
    }
  else
    {
      flush(s);
    }

  s->stop = false;
  s->final = false;
  return s->failed ? -EIO : OK;
}

static int reserve(struct audio_lowerhalf_s *dev)
{
  struct stream_s *s = (struct stream_s *)dev;
  if (s->reserved || s->failed)
    {
      return s->failed ? -EIO : -EBUSY;
    }

  s->reserved = true;
  return OK;
}

static int release(struct audio_lowerhalf_s *dev)
{
  struct stream_s *s = (struct stream_s *)dev;
  int ret = stop(dev);
  s->reserved = false;
  s->rate = 0;
  return ret;
}

static int pause_stream(struct audio_lowerhalf_s *dev)
{
  ((struct stream_s *)dev)->paused = true;
  return OK;
}

static int resume_stream(struct audio_lowerhalf_s *dev)
{
  ((struct stream_s *)dev)->paused = false;
  return OK;
}

static int getcaps(struct audio_lowerhalf_s *dev, int type,
                   struct audio_caps_s *caps)
{
  struct stream_s *s = (struct stream_s *)dev;
  unsigned int direction = s->rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT;
  if (!caps || caps->ac_len < sizeof(*caps))
    {
      return -EINVAL;
    }

  caps->ac_controls.w = 0;
  caps->ac_format.hw = 0;
  caps->ac_channels = s->rx ? 2 : 1;
  if (type == AUDIO_TYPE_QUERY)
    {
      if (caps->ac_subtype == AUDIO_TYPE_QUERY)
        {
          caps->ac_controls.b[0] = direction;
          caps->ac_format.hw = 1u << (AUDIO_FMT_PCM - 1);
        }
      else if (caps->ac_subtype == AUDIO_FMT_PCM)
        {
          caps->ac_controls.b[0] = AUDIO_SUBFMT_PCM_S16_LE;
        }
    }
  else if (type == direction)
    {
      caps->ac_channels |= caps->ac_channels << 4;
      caps->ac_controls.hw[0] = AUDIO_SAMP_RATE_8K | AUDIO_SAMP_RATE_16K |
                                AUDIO_SAMP_RATE_32K | AUDIO_SAMP_RATE_48K;
    }
  else
    {
      caps->ac_channels = 0;
      caps->ac_subtype = AUDIO_TYPE_QUERY;
    }

  return caps->ac_len;
}

static int configure(struct audio_lowerhalf_s *dev,
                     const struct audio_caps_s *caps)
{
  struct stream_s *s = (struct stream_s *)dev;
  unsigned int rate;
  if (!caps || !s->reserved || s->worker || s->count ||
      caps->ac_type != (s->rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT) ||
      caps->ac_channels != (s->rx ? 2 : 1) ||
      (caps->ac_subtype && caps->ac_subtype != AUDIO_FMT_PCM) ||
      (caps->ac_format.hw && caps->ac_format.hw != AUDIO_SUBFMT_PCM_S16_LE) ||
      caps->ac_controls.b[2] != 16 || caps->ac_controls.b[3])
    {
      return -EINVAL;
    }

  rate = caps->ac_controls.hw[0];
  if (rate != 8000 && rate != 16000 && rate != 32000 && rate != 48000)
    {
      return -EINVAL;
    }

  s->rate = rate;
  return OK;
}

static int audio_ioctl(struct audio_lowerhalf_s *dev, int cmd,
                       unsigned long arg)
{
  struct ap_buffer_info_s *info = (struct ap_buffer_info_s *)arg;
  if (cmd != AUDIOIOC_GETBUFFERINFO && cmd != AUDIOIOC_SETBUFFERINFO)
    {
      return -ENOTTY;
    }

  if (!info)
    {
      return -EINVAL;
    }

  if (cmd == AUDIOIOC_SETBUFFERINFO &&
      (info->nbuffers != BUFFERS || info->buffer_size != PERIOD))
    {
      return -ENOTSUP;
    }

  info->nbuffers = BUFFERS;
  info->buffer_size = PERIOD;
  return OK;
}

static const struct audio_ops_s g_ops =
{
  .getcaps       = getcaps,
  .configure     = configure,
  .shutdown      = release,
  .start         = start,
  .stop          = stop,
  .pause         = pause_stream,
  .resume        = resume_stream,
  .enqueuebuffer = enqueue,
  .ioctl         = audio_ioctl,
  .reserve       = reserve,
  .release       = release
};

static void setup(struct stream_s *s, bool rx, unsigned int pin)
{
  s->dev.ops = &g_ops;
  s->rx = rx;
  s->power = pin;
  nxsem_init(&s->wake, 0, 0);
  nxsem_init(&s->exited, 0, 0);
}

int sf57_audio_initialize(unsigned int pa_enable, unsigned int mic_enable)
{
  int ret = audio_power(pa_enable, false);
  if (ret == OK)
    {
      ret = audio_power(mic_enable, false);
    }

  if (ret == OK)
    {
      setup(&g_dac, false, pa_enable);
      setup(&g_mic, true, mic_enable);
      ret = audio_register("pcm0", &g_dac.dev);
      if (ret == OK)
        {
          ret = audio_register("pcm1", &g_mic.dev);
          if (ret < 0)
            {
              audio_unregister("pcm0", &g_dac.dev);
            }
        }
    }

  return ret;
}
