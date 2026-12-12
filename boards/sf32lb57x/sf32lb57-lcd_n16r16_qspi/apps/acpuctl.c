/* SPDX-License-Identifier: Apache-2.0 */
/* On-demand diagnostics for the high-performance Cortex-M33 peer. */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/crc32.h>
#include <nuttx/rpmsg/rpmsg.h>
#include <nuttx/semaphore.h>
#include <arch/chip/sf57_acpu.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int status(void)
{
  struct sf57_acpu_status_s s;
  int ret = sf57_acpu_status(&s);
  if (ret < 0) return ret;
  printf("ACPU %s vtor=%08lx cpuid=%08lx tx=%lu accepted=%lu "
         "irq_a=%lu irq_h=%lu boots=%lu timeouts=%lu fault=%08lx\n",
         s.running ? "running" : "stopped",
         (unsigned long)s.vtor, (unsigned long)s.cpuid,
         (unsigned long)s.tx, (unsigned long)s.accepted,
         (unsigned long)s.irqs_a, (unsigned long)s.irqs_h,
         (unsigned long)s.boots, (unsigned long)s.timeouts,
         (unsigned long)s.fault);
  return OK;
}

static int ping(unsigned int count)
{
  struct timespec now;
  int ret;
  clock_gettime(CLOCK_MONOTONIC, &now);
  uint32_t nonce = (uint32_t)now.tv_nsec ^ 0xf057acedu;
  for (unsigned int i = 0; i < count; i++)
    {
      ret = sf57_acpu_ping(nonce + i);
      if (ret < 0) return ret;
    }

  printf("ACPU RPMsg echo=%u/%u nonce=%08lx\n",
         count, count, (unsigned long)nonce);
  return OK;
}

/* Independent application endpoint. The benchmark uses the ordinary
 * NuttX RPMsg API and never accesses either mailbox or its shared SRAM.
 */

struct client_s
{
  struct rpmsg_endpoint ept;
  sem_t done;
  sem_t released;
  int status;
  uint32_t remote;
  size_t len;
  uint8_t echo[SF57_ACPU_MAX_DATA];
  struct sf57_acpu_load_s load;
};

static uint64_t now_us(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
}

static int received(struct rpmsg_endpoint *ept, void *data, size_t len,
                    uint32_t src, void *priv)
{
  struct client_s *c = priv;
  c->status = -EBADMSG;
  if (src == c->remote && len == c->len)
    {
      if (src == SF57_ACPU_LOAD)
        {
          memcpy(&c->load, data, len);
          c->status = OK;
        }
      else if (!memcmp(c->echo, data, len))
        {
          c->status = OK;
        }
    }

  rpmsg_post(ept, &c->done);
  return RPMSG_SUCCESS;
}

static void released(struct rpmsg_endpoint *ept)
{
  struct client_s *c = ept->priv;
  ept->rdev = NULL;
  nxsem_post(&c->released);
}

static void connected(struct rpmsg_device *dev, void *priv)
{
  struct client_s *c = priv;
  const char *name = rpmsg_get_cpuname(dev);
  if (name && !strcmp(name, SF57_ACPU_NAME))
    {
      c->ept.priv = c;
      c->ept.release_cb = released;
      c->status = rpmsg_create_ept(&c->ept, dev, "sf57-bench", RPMSG_ADDR_ANY,
                                   SF57_ACPU_ECHO, received, NULL);
    }
}

static void disconnected(struct rpmsg_device *dev, void *priv)
{
  struct client_s *c = priv;
  if (c->ept.rdev == dev)
    {
      rpmsg_destroy_ept(&c->ept);
      nxsem_wait_uninterruptible(&c->released);
      c->status = -ENODEV;
      nxsem_post(&c->done);
    }
}

static int roundtrips(struct client_s *c, unsigned int count, unsigned int size)
{
  uint64_t start = now_us();
  c->remote = SF57_ACPU_ECHO;
  c->len = size;
  for (unsigned int i = 0; i < count; i++)
    {
      memcpy(c->echo, &i, sizeof(i));
      int ret = rpmsg_trysend(&c->ept, c->echo, size);
      if (ret < 0) return ret;
      ret = rpmsg_tickwait(&c->ept, &c->done, SEC2TICK(1));
      if (ret < 0) return ret;
      if (c->status < 0) return c->status;
    }

  uint64_t us = now_us() - start;
  if (!us) return -ERANGE;
  printf("ACPU RPMsg bytes=%u frames=%u elapsed_us=%lu mean_rtt_ns=%lu "
         "duplex_Bps=%lu\n", size, count, (unsigned long)us,
         (unsigned long)(us * 1000 / count),
         (unsigned long)(2000000ull * count * size / us));
  return OK;
}

static int load_test(struct client_s *c)
{
  uint32_t check = UINT32_MAX;
  c->remote = SF57_ACPU_LOAD;
  c->len = sizeof(c->load);
  uint64_t start = now_us();
  int ret = rpmsg_trysendto(&c->ept, c->echo, sizeof(c->echo), c->remote);
  if (ret < 0) return ret;

  /* Execute an independent table-based CRC on HCPU while the worker
   * computes the same value bit-by-bit. The payload crosses C3 once.
   */

  for (unsigned int i = 0; i < SF57_ACPU_REPEAT; i++)
    {
      check = crc32part(c->echo, sizeof(c->echo), check);
    }

  uint64_t local = now_us() - start;
  ret = rpmsg_tickwait(&c->ept, &c->done, SEC2TICK(2));
  if (ret < 0) return ret;
  if (c->status < 0) return c->status;
  printf("ACPU load bytes=%u crc=%08lx hcpu_crc=%08lx acpu_cycles=%lu "
         "hcpu_us=%lu total_us=%lu\n",
         (unsigned int)sizeof(c->echo) * SF57_ACPU_REPEAT,
         (unsigned long)c->load.crc, (unsigned long)~check,
         (unsigned long)c->load.cycles, (unsigned long)local,
         (unsigned long)(now_us() - start));
  return c->load.crc == ~check && c->load.cycles ? OK : -EBADMSG;
}

static int benchmark(unsigned int count)
{
  struct client_s c = { .status = -ENODEV };
  int ret = sf57_acpu_start();
  bool owner = ret == OK;
  if (!owner && ret != -EALREADY) return ret;
  nxsem_init(&c.done, 0, 0);
  nxsem_init(&c.released, 0, 0);
  ret = rpmsg_register_callback(&c, connected, disconnected, NULL, NULL);
  if (ret >= 0)
    {
      ret = c.status;
      if (ret == OK)
        {
          printf("ACPU RPMsg app local=%lu remote=%u\n",
                 (unsigned long)c.ept.addr, SF57_ACPU_ECHO);
          for (unsigned int i = 0; i < sizeof(c.echo); i++)
            {
              c.echo[i] = (uint8_t)(i ^ 0x57);
            }

          ret = roundtrips(&c, count, sizeof(uint32_t));
          if (ret == OK) ret = roundtrips(&c, count, sizeof(c.echo));
          if (ret == OK) ret = load_test(&c);
        }

      rpmsg_unregister_callback(&c, connected, disconnected, NULL, NULL);
    }

  nxsem_destroy(&c.released);
  nxsem_destroy(&c.done);
  if (owner || ret == -ETIMEDOUT) sf57_acpu_stop();
  if (ret == OK) puts("ACPU RPMsg bench PASS");
  return ret;
}

static int test(void)
{
  struct sf57_acpu_status_s s;
  uint32_t crc;
  int ret = sf57_acpu_start();
  if (ret < 0) return ret;
  ret = ping(32);
  if (ret < 0) goto out;
  ret = sf57_acpu_crc32("123456789", 9, &crc);
  if (ret < 0) goto out;
  printf("ACPU RPMsg CRC32=%08lx\n", (unsigned long)crc);
  if (crc != 0xcbf43926u)
    {
      ret = -EBADMSG;
      goto out;
    }

  ret = sf57_acpu_status(&s);
  if (ret < 0) goto out;
  if (s.tx < 33 || s.tx != s.accepted || s.irqs_a < s.tx ||
      s.irqs_h <= s.tx || s.fault)
    {
      ret = -EIO;
      goto out;
    }

  status();
  ret = sf57_acpu_timeout_test();
  if (ret < 0) goto out;
  ret = sf57_acpu_status(&s);
  if (ret < 0) goto out;
  if (s.running || !s.timeouts || s.tx != s.accepted)
    {
      ret = -EIO;
      goto out;
    }

  puts("ACPU remote stall confirmed, timeout reset complete");
  ret = sf57_acpu_start();
  if (ret < 0) return ret;
  ret = ping(4);

out:
  sf57_acpu_stop();
  if (ret == OK) puts("ACPU RPMsg test PASS");
  return ret;
}

int main(int argc, char *argv[])
{
  int ret;
  if (argc == 2 && !strcmp(argv[1], "start"))
    {
      ret = sf57_acpu_start();
    }
  else if (argc == 2 && !strcmp(argv[1], "stop"))
    {
      ret = sf57_acpu_stop();
    }
  else if (argc == 2 && !strcmp(argv[1], "status"))
    {
      ret = OK;
    }
  else if (argc == 2 && !strcmp(argv[1], "test"))
    {
      ret = test();
    }
  else if (argc == 2 && !strcmp(argv[1], "timeout"))
    {
      ret = sf57_acpu_timeout_test();
    }
  else if ((argc == 2 || argc == 3) &&
           (!strcmp(argv[1], "ping") || !strcmp(argv[1], "bench")))
    {
      bool bench = !strcmp(argv[1], "bench");
      char *end = NULL;
      unsigned long n = argc == 2 ? (bench ? 500 : 1) :
                        strtoul(argv[2], &end, 10);
      if (!n || n > 10000 || (end && *end)) goto usage;
      ret = bench ? benchmark(n) : ping(n);
    }
  else if (argc == 3 && !strcmp(argv[1], "crc32"))
    {
      uint32_t crc;
      ret = sf57_acpu_crc32(argv[2], strlen(argv[2]), &crc);
      if (ret == OK) printf("ACPU RPMsg CRC32=%08lx\n", (unsigned long)crc);
    }
  else
    {
usage:
      puts("usage: acpuctl start|status|ping [count]|crc32 TEXT|timeout|stop|test|bench [count]");
      return EXIT_FAILURE;
    }

  if (ret < 0) printf("acpuctl %s failed: %d\n", argv[1], ret);
  if (status() < 0) ret = -EIO;
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
