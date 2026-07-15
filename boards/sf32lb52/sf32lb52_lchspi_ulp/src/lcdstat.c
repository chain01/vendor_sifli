/****************************************************************************
 * boards/sf32lb52/sf32lb52_lchspi_ulp/src/lcdstat.c
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../drivers/lcd/sf32lb_lcd_ioctl.h"
#include "sf32lb52_lvgl_stats.h"

static void lcdstat_print_duration(const char *name, uint32_t count,
                                   uint32_t total, uint32_t maximum)
{
  printf("%s: count=%" PRIu32 " total_ticks=%" PRIu32
         " avg_ticks=%" PRIu32 " max_ticks=%" PRIu32 "\n",
         name, count, total, count == 0 ? 0 : total / count, maximum);
}

int main(int argc, FAR char *argv[])
{
  struct sf32lb_lcd_stats_s stats;
  struct sf32lb52_lvgl_display_stats_s lvgl_stats;
  int fd;

  fd = open("/dev/lcd0", O_RDWR | O_CLOEXEC);
  if (fd < 0)
    {
      fprintf(stderr, "lcdstat: cannot open /dev/lcd0: %d\n", errno);
      return EXIT_FAILURE;
    }

  if (argc == 2 && strcmp(argv[1], "reset") == 0)
    {
      if (ioctl(fd, SF32LB_LCDIOC_RESETSTATS, 0) < 0)
        {
          fprintf(stderr, "lcdstat: reset failed: %d\n", errno);
          close(fd);
          return EXIT_FAILURE;
        }

      printf("lcdstat: statistics reset\n");
      (void)sf32lb52_lvgl_reset_display_stats();
      close(fd);
      return EXIT_SUCCESS;
    }

  if (argc != 1)
    {
      fprintf(stderr, "Usage: lcdstat [reset]\n");
      close(fd);
      return EXIT_FAILURE;
    }

  if (ioctl(fd, SF32LB_LCDIOC_GETSTATS,
            (unsigned long)(uintptr_t)&stats) < 0)
    {
      fprintf(stderr, "lcdstat: query failed: %d\n", errno);
      close(fd);
      return EXIT_FAILURE;
    }

  printf("LCD transfer: submit=%" PRIu32 " complete=%" PRIu32
         " error=%" PRIu32 " timeout=%" PRIu32 " line_irq=%" PRIu32
         " pixels=%" PRIu32 "\n",
         stats.submit_count, stats.complete_count, stats.error_count,
         stats.timeout_count, stats.line_irq_count, stats.transfer_pixels);
  lcdstat_print_duration("xfer", stats.complete_count + stats.error_count,
                         stats.xfer_ticks_total, stats.xfer_ticks_max);
  lcdstat_print_duration("waitarea", stats.waitarea_count,
                         stats.waitarea_ticks_total,
                         stats.waitarea_ticks_max);
  lcdstat_print_duration("waitwrite", stats.waitwrite_count,
                         stats.waitwrite_ticks_total,
                         stats.waitwrite_ticks_max);
  printf("last_area: row=%d..%d col=%d..%d\n",
         stats.last_row_start, stats.last_row_end,
         stats.last_col_start, stats.last_col_end);
  printf("duration unit: NuttX system tick (this board: 1 ms)\n");

  if (sf32lb52_lvgl_get_display_stats(&lvgl_stats) == OK)
    {
      printf("LVGL display: copy=%" PRIu32 " complete=%" PRIu32
             " bytes=%" PRIu32
             " ready=%" PRIu32 " joins=%" PRIu32
             " full_clip=%" PRIu32 " deferred=%" PRIu32
             " early=%" PRIu32
             " submit=%" PRIu32 " pending_wait=%" PRIu32
             " state_error=%" PRIu32 "\n",
             lvgl_stats.copy_count, lvgl_stats.copy_complete_count,
             lvgl_stats.copy_bytes,
             lvgl_stats.frame_ready_count, lvgl_stats.clip_join_count,
             lvgl_stats.full_frame_clip_count,
             lvgl_stats.deferred_submit_count,
             lvgl_stats.early_submit_count,
             lvgl_stats.submit_count, lvgl_stats.pending_wait_count,
             lvgl_stats.state_error_count);
      printf("LVGL scanout: ready=%" PRIu32 " queued=%" PRIu32
             " flush_complete=%" PRIu32 " backpressure_wait=%" PRIu32
             " stale_join=%" PRIu32 "\n",
             lvgl_stats.scanout_ready_count,
             lvgl_stats.scanout_queued_count,
             lvgl_stats.scanout_flush_complete_count,
             lvgl_stats.scanout_backpressure_wait_count,
             lvgl_stats.scanout_stale_join_count);
      lcdstat_print_duration("display_copy", lvgl_stats.copy_count,
                             lvgl_stats.copy_ticks_total,
                             lvgl_stats.copy_ticks_max);
    }

  close(fd);
  return EXIT_SUCCESS;
}
