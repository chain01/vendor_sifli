/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/board.h>
#include <nuttx/fs/fs.h>
#include <errno.h>
#include <arch/chip/perf.h>
#include <syslog.h>

#if CONFIG_MM_REGIONS > 1
extern int sf57_psram_result(size_t *bytes);
#endif

#ifdef CONFIG_MTD
extern int sf57_nor_register(const char *path);
#endif

int board_app_initialize(uintptr_t arg)
{
  int ret;
#ifdef CONFIG_SF57_CPUFREQ
  ret = sf57_cpufreq_register();
  if (ret < 0) syslog(LOG_ERR, "SF57 cpufreq: %d\n", ret);
#endif

#if CONFIG_MM_REGIONS > 1
  size_t bytes;
  int status = sf57_psram_result(&bytes);

  syslog(LOG_INFO, "SF57: PSRAM test %u bytes, status %d\n",
         (unsigned int)bytes, status);
#endif
#ifdef CONFIG_FS_PROCFS
  ret = nx_mount(NULL, "/proc", "procfs", 0, NULL);
  if (ret < 0 && ret != -EBUSY)
    {
      return ret;
    }
#endif
#ifdef CONFIG_MTD
  ret = sf57_nor_register("/dev/nor-data");
#  ifdef CONFIG_FS_LITTLEFS
  if (ret == OK)
    {
      ret = nx_mount("/dev/nor-data", "/data", "littlefs", 0, NULL);
    }
#  endif

  /* Leave damaged or unformatted media available for explicit recovery. */
  if (ret < 0)
    {
      syslog(LOG_WARNING, "SF57: NOR data setup returned %d\n", ret);
    }
#endif
  return OK;
}
