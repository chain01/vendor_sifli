/* SPDX-License-Identifier: Apache-2.0 */
/* Explicit operations only. Never format a card or truncate a user file. */

#include <nuttx/config.h>
#include <nuttx/atomic.h>
#include <nuttx/sched.h>
#include <nuttx/fs/fs.h>
#include <nuttx/fs/ioctl.h>
#include <nuttx/mutex.h>
#include <arch/board/sf57_tf.h>
#include <arch/chip/peripherals.h>
#include <sys/mount.h>
#include <unistd.h>
#include <fcntl.h>
#include <inttypes.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tfbench.h"

#define TEST_PATH  SF57_TF_DIR "/SF57CHK.TMP"
#define TEST_SIZE  8193u

static mutex_t g_command = NXMUTEX_INITIALIZER;

static int status(bool want_write)
{
  struct sf57_tf_status_s s;
  struct inode *dev;
  struct geometry geo;
  int ret;

  sf57_tf_status(&s);
  printf("TF " SF57_TF_SOCKET ": ready=%u present=%u probing=%u "
         "changes=%lu detect_errors=%lu\n",
         s.ready, s.present, s.probing, s.changes, s.errors);
  if (!s.ready || s.probing) return -EAGAIN;
  if (!s.present) return want_write ? -ENODEV : OK;

  ret = open_blockdriver(SF57_TF_DEV, MS_RDONLY, &dev);
  if (ret == -ENOENT) puts("TF detected but SD card not enumerated");
  if (ret < 0) return ret;
  if (want_write && atomic_read(&dev->i_crefs) != 2)
    {
      close_blockdriver(dev);
      puts("TF busy, unmount and close all users first");
      return -EBUSY;
    }

  ret = dev->u.i_bops->geometry(dev, &geo);
  close_blockdriver(dev);
  if (ret < 0) return ret;
  if (!geo.geo_available) return -ENODEV;
  printf(SF57_TF_HOST ": %u-bit %s sectors=%" PRIu64 " size=%u writable=%u\n",
         s.width, SF57_TF_DEV, (uint64_t)geo.geo_nsectors,
         (unsigned)geo.geo_sectorsize, geo.geo_writeenabled);
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  struct sf57_sd_stats_s stats;
  sf57_sdio_stats(&stats);
  printf("TF DMA clock=%lu max_blocks=%u reads=%lu writes=%lu errors=%lu\n",
         (unsigned long)stats.hz, CONFIG_MMCSD_MULTIBLOCK_LIMIT,
         (unsigned long)stats.reads, (unsigned long)stats.writes,
         (unsigned long)stats.errors);
#endif
  if (!geo.geo_nsectors || geo.geo_sectorsize != 512) return -EINVAL;
  return want_write && !geo.geo_writeenabled ? -EROFS : OK;
}

bool tfctl_unchanged(uint32_t generation)
{
  struct sf57_tf_status_s s;
  sf57_tf_status(&s);
  return s.ready && s.present && !s.probing && s.changes == generation;
}

/* Capacity comes from the cached CSD. Verify that the selected card
 * still responds by reading one sector, without disclosing its contents.
 */

static int probe(uint32_t generation)
{
  uint8_t sector[512];
  struct inode *dev;
  struct geometry geo;
  int ret;

  if (!tfctl_unchanged(generation)) return -ENODEV;
  ret = open_blockdriver(SF57_TF_DEV, MS_RDONLY, &dev);
  if (ret < 0) return ret;
  ret = dev->u.i_bops->geometry(dev, &geo);
  if (ret >= 0 && (!geo.geo_available || !geo.geo_nsectors ||
                   geo.geo_sectorsize != sizeof(sector)))
    ret = -ENODEV;
  if (ret >= 0)
    {
      ssize_t n = dev->u.i_bops->read(dev, sector, 0, 1);
      ret = n == 1 ? OK : n < 0 ? (int)n : -EIO;
    }

  close_blockdriver(dev);
  if (ret >= 0 && !tfctl_unchanged(generation)) ret = -ENODEV;
  if (ret == OK) puts("TF sector 0 read PASS bytes=512");
  return ret;
}

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
/* Compare the same sectors through PIO and DMA without printing card
 * contents. Include a misaligned destination and a one-sector tail.
 */

static int compare_reads(uint32_t generation)
{
  const unsigned int count = CONFIG_MMCSD_MULTIBLOCK_LIMIT + 1;
  const unsigned int sizes[] = {2, count - 1, count};
  struct inode *dev;
  struct geometry geo;
  uint8_t *buf;
  uint8_t *dst;
  int ret;

  if (!tfctl_unchanged(generation)) return -ENODEV;
  ret = open_blockdriver(SF57_TF_DEV, MS_RDONLY, &dev);
  if (ret < 0) return ret;

  ret = dev->u.i_bops->geometry(dev, &geo);
  if (ret >= 0 && (!geo.geo_available || geo.geo_nsectors < count ||
                   geo.geo_sectorsize != 512)) ret = -ENODEV;
  if (ret >= 0 && atomic_read(&dev->i_crefs) != 2) ret = -EBUSY;
  buf = ret < 0 ? NULL : malloc(2 * 512 * count + 2);
  if (ret >= 0 && buf == NULL) ret = -ENOMEM;
  if (buf != NULL)
    {
      dst = buf + 512 * count + 1;
      for (unsigned int i = 0; i < count && ret >= 0; i++)
        {
          if (!tfctl_unchanged(generation)) ret = -ENODEV;
          else if (dev->u.i_bops->read(dev, buf + i * 512, i, 1) != 1)
            ret = -EIO;
        }

      for (unsigned int i = 0; i < sizeof(sizes) / sizeof(*sizes) &&
           ret >= 0; i++)
        {
          unsigned int n = sizes[i];
          size_t bytes = 512 * n;
          memset(dst - 1, 0xa5, bytes + 2);
          if (!tfctl_unchanged(generation)) ret = -ENODEV;
          else if (dev->u.i_bops->read(dev, dst, 0, n) != (ssize_t)n ||
                   dst[-1] != 0xa5 || dst[bytes] != 0xa5 ||
                   memcmp(dst, buf, bytes) != 0) ret = -EIO;
        }

      free(buf);
    }

  close_blockdriver(dev);
  if (!tfctl_unchanged(generation)) ret = -ENODEV;
  if (ret == OK) printf("TF compare PASS 2/%u/%u sectors\n", count - 1, count);
  return ret;
}
#endif

/* A short power interruption can reset the card without toggling the
 * mechanical switch. Re-select only while idle. Never retry a write or
 * invalidate a mounted volume. On this single-core target the tree and
 * this read-only descriptor must be the only references before EJECT.
 */

static int rescan(void)
{
  struct sf57_tf_status_s s;
  struct inode *dev;
  int ret;

  sf57_tf_status(&s);
  if (!tfctl_unchanged(s.changes)) return -ENODEV;
  ret = open_blockdriver(SF57_TF_DEV, MS_RDONLY, &dev);
  if (ret < 0) return ret;

  sched_lock();
  if (atomic_read(&dev->i_crefs) != 2)
    ret = -EBUSY;
  else if (!dev->u.i_bops->ioctl)
    ret = -ENOTSUP;
  else
    ret = dev->u.i_bops->ioctl(dev, BIOC_EJECT, 0);

  sched_unlock();
  if (ret == OK)
    {
      ret = tfctl_unchanged(s.changes) ?
            dev->u.i_bops->ioctl(dev, BIOC_PROBE, 0) : -ENODEV;
    }

  close_blockdriver(dev);
  if (ret == -EBUSY) puts("TF busy, unmount and close all users first");
  if (ret < 0) return ret;
  ret = probe(s.changes);
  if (ret == OK) puts("TF rescan PASS");
  return ret;
}

/* Only the initial sector-zero read may trigger one recovery. rescan()
 * checks exclusive access and uses the raw probe(), so there is no
 * recursion or retry of a data operation, remount or final check.
 */

static int initial_probe(uint32_t generation)
{
  int ret = probe(generation);
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  if (ret == -ETIMEDOUT && tfctl_unchanged(generation))
    {
      puts("TF first read timed out, checking idle slot for rescan");
      ret = rescan();
      if (!tfctl_unchanged(generation)) return -ENODEV;
    }
#endif
  return ret;
}

static int transfer(bool writing, uint32_t generation)
{
  /* Exercise sector boundaries and a short final block. */
  uint8_t data[1021];
  size_t offset = 0;
  int ret = OK;
  int fd = open(TEST_PATH, writing ? O_CREAT | O_EXCL | O_WRONLY : O_RDONLY,
                0600);
  if (fd < 0) return -errno;
  while (offset < TEST_SIZE)
    {
      size_t n = TEST_SIZE - offset;
      if (n > sizeof(data)) n = sizeof(data);
      if (!tfctl_unchanged(generation))
        {
          ret = -ENODEV;
          break;
        }

      if (writing)
        {
          for (size_t i = 0; i < n; i++)
            data[i] = (uint8_t)((offset + i) * 73u ^ ((offset + i) >> 8));
        }

      ssize_t done = writing ? write(fd, data, n) : read(fd, data, n);
      if (done <= 0)
        {
          ret = done < 0 ? -errno : -EIO;
          break;
        }

      if (!writing)
        {
          for (size_t i = 0; i < (size_t)done; i++)
            if (data[i] != (uint8_t)((offset + i) * 73u ^ ((offset + i) >> 8)))
              {
                printf("TF mismatch at %u\n", (unsigned)(offset + i));
                ret = -EIO;
                break;
              }
          if (ret < 0) break;
        }

      offset += done;
    }

  if (ret == OK && writing && fsync(fd) < 0) ret = -errno;
  if (ret == OK && !writing && read(fd, data, 1) != 0) ret = -EIO;
  if (close(fd) < 0 && ret == OK) ret = -errno;
  return ret;
}

int tfctl_mount(void)
{
  return mount(SF57_TF_DEV, SF57_TF_DIR, "vfat", 0, NULL) < 0 ? -errno : OK;
}

static int check(void)
{
  struct sf57_tf_status_s s;
  sf57_tf_status(&s);
  int ret = status(true);
  if (ret < 0) return ret;
  ret = initial_probe(s.changes);
  if (ret < 0) return ret;
  ret = tfctl_mount();
  if (ret < 0) return ret;

  ret = tfctl_unchanged(s.changes) ? transfer(true, s.changes) : -ENODEV;
  if (ret == -EEXIST) puts("TF check skipped, " TEST_PATH " already exists");
  if (umount(SF57_TF_DIR) < 0) return -errno;
  if (ret < 0) return ret;
  if (!tfctl_unchanged(s.changes)) return -ENODEV;
  ret = tfctl_mount();
  if (ret < 0) return ret;
  ret = tfctl_unchanged(s.changes) ? transfer(false, s.changes) : -ENODEV;
  if (ret == OK && !tfctl_unchanged(s.changes)) ret = -ENODEV;
  if (ret == OK && unlink(TEST_PATH) < 0) ret = -errno;
  if (umount(SF57_TF_DIR) < 0) return -errno;
  if (ret == OK) ret = probe(s.changes);
  if (ret == OK)
    printf("TF PASS bytes=%u fsync remount readback cleanup\n", TEST_SIZE);
  return ret;
}

int main(int argc, char **argv)
{
  int ret = nxmutex_lock(&g_command);
  if (ret < 0) return EXIT_FAILURE;
  if (argc == 1 || (argc == 2 && !strcmp(argv[1], "status")))
    ret = status(false);
  else if (argc == 2 && !strcmp(argv[1], "probe"))
    {
      struct sf57_tf_status_s s;
      sf57_tf_status(&s);
      ret = initial_probe(s.changes);
    }
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  else if (argc == 2 && !strcmp(argv[1], "compare"))
    {
      struct sf57_tf_status_s s;
      sf57_tf_status(&s);
      ret = initial_probe(s.changes);
      if (ret == OK) ret = compare_reads(s.changes);
    }
#endif
  else if (argc == 2 && !strcmp(argv[1], "rescan"))
    ret = rescan();
  else if (argc == 2 && !strcmp(argv[1], "check"))
    ret = check();
  else if (argc >= 2 && (!strcmp(argv[1], "bench") ||
                         !strcmp(argv[1], "fetch") ||
                         !strcmp(argv[1], "net")))
    {
      struct sf57_tf_status_s s;
      sf57_tf_status(&s);
      if (strcmp(argv[1], "net"))
        {
          ret = status(true);
          if (ret == OK) ret = initial_probe(s.changes);
        }

      if (ret == OK) ret = tfbench_run(argc, argv, s.changes);
    }
  else if (argc == 2 && !strcmp(argv[1], "mount"))
    {
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
      struct sf57_tf_status_s s;
      sf57_tf_status(&s);
      ret = initial_probe(s.changes);
      if (ret == OK && !tfctl_unchanged(s.changes)) ret = -ENODEV;
#endif
      if (ret == OK) ret = tfctl_mount();
    }
  else if (argc == 2 && !strcmp(argv[1], "umount"))
    ret = umount(SF57_TF_DIR) < 0 ? -errno : OK;
  else
    {
      puts("usage: tfctl [status|probe|rescan|mount|umount|check|bench [MiB [16|32 KiB]]]");
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
      puts("       tfctl compare");
#endif
#ifdef CONFIG_NETUTILS_WEBCLIENT
      puts("       tfctl {fetch|net} http://host:port/file bytes crc32hex");
#endif
      ret = -EINVAL;
    }

  nxmutex_unlock(&g_command);
  if (ret < 0) printf("TF error=%d\n", ret);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
