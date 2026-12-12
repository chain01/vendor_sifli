/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/mutex.h>
#ifdef CONFIG_SF57_BOARD_BLUETOOTH
#  include <arch/chip/bluetooth.h>
#endif
#ifdef CONFIG_SF57_WIFI
#  include <arch/chip/sdmmc2.h>
#  ifdef CONFIG_SF57_WIFI_AIC
#    include "aic8800_wifi.h"
#  endif
#endif
#include <nuttx/signal.h>
#include <nuttx/board.h>
#ifdef CONFIG_SF57_BOARD_DISPLAY
#  include <nuttx/lcd/lcd_dev.h>
#endif
#ifdef CONFIG_SF57_BOARD_INPUT
#  include <arch/board/sf57_input.h>
#endif
#ifdef CONFIG_SF57_EPD_INPUT
#  include <arch/board/sf57_epd_input.h>
#endif
#ifdef CONFIG_SF57_EPD_DISPLAY
#  include <arch/board/sf57_epd.h>
#endif
#ifdef CONFIG_SF57_AW9523
#  include "aw9523.h"
#endif
#ifdef CONFIG_CDCACM
#  include <nuttx/usb/cdcacm.h>
#endif
#include <nuttx/arch.h>
#include <sys/boardctl.h>
#ifdef CONFIG_SF57_ONESHOT
#  include <nuttx/timers/oneshot.h>
#endif
#include <nuttx/fs/fs.h>
#include <errno.h>
#include <stdbool.h>
#include <arch/chip/perf.h>
#include <arch/board/board.h>
#include <arch/board/sf57_layout.h>
#include <syslog.h>
#if defined(CONFIG_SF57_BOARD_IO) || defined(CONFIG_SF57_GPDMA) || \
    defined(CONFIG_SF57_I2C) || defined(CONFIG_SF57_SPI) || \
    defined(CONFIG_SF57_GPIO) || defined(CONFIG_SF57_SDCARD)
#  include <arch/chip/peripherals.h>
#endif
#if defined(CONFIG_SF57_SPI) && defined(CONFIG_SPI_DRIVER)
#  include <nuttx/spi/spi_transfer.h>
#endif

#if CONFIG_MM_REGIONS > 1
extern int sf57_psram_result(size_t *bytes);
#endif

#ifdef CONFIG_SF57_NOR
extern int sf57_nor_register(const char *path);
#endif
#ifdef CONFIG_SF57_GPADC
#  include <arch/chip/sf57_adc.h>
#endif
#ifdef CONFIG_SF57_TIMER
#  include <arch/chip/sf57_timer.h>
#endif
#ifdef CONFIG_SF57_TSEN
extern int sf57_tsen_initialize(void);
#endif
#ifdef CONFIG_SF57_WDT1
extern int sf57_wdt1_initialize(void);
#endif
#ifdef CONFIG_SF57_WDT
extern int sf57_wdt_initialize(void);
#endif
#ifdef CONFIG_SF57_SDCARD
#  include <arch/board/sf57_tf.h>
#endif

#ifdef CONFIG_BOARDCTL_RESET_CAUSE
extern void sf57_reset_capture(void);
#endif

#ifdef CONFIG_SF57_ONESHOT
extern FAR struct oneshot_lowerhalf_s *sf57_oneshot_initialize(void);
#endif

#ifdef CONFIG_CDCACM
extern int cdcacm_initialize(int minor, FAR void **handle);
#endif
#ifdef CONFIG_USBADB
extern FAR void *usbdev_adb_initialize(void);
#endif

#ifdef CONFIG_SF57_BOARD_BLUETOOTH
/* On this module P1_0 selects the internal SF32 RF path when high. Set
 * its output latch before switching direction, preserving all other pins.
 */
static int sf57_board_bluetooth(FAR struct i2c_master_s *i2c)
{
  const uint8_t ant = 1u << 0;
  int ret = aw9523_lock();
  if (ret < 0)
    {
      return ret;
    }

  ret = aw9523_verify_id_locked(i2c, SF57_AW9523_ADDR);
  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1, ant, ant);
    }

  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_LEDMODE1, ant, ant);
    }

  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_CFG1, ant, 0);
    }

  aw9523_unlock();
  return ret < 0 ? ret : sf57_bluetooth_register();
}
#endif

#if defined(CONFIG_SF57_WIFI) && !defined(CONFIG_SF57_BOARD_EPD)
/* Board AW9523B wiring (I2C1 7-bit address 0x59):
 *   P1_5 = WF_3V3 enable, P1_4 = PWRKEY, P1_0 = RF antenna switch (0 = AIC),
 *   P0_7 = host-wake -> Wi-Fi.
 */

#define AW9523_WF_3V3        (1u << 5)
#define AW9523_WF_PWRKEY     (1u << 4)
#define AW9523_WF_ANT        (1u << 0)
#define AW9523_WF_WAKE       (1u << 7)

int sf57_wifi_power(FAR struct i2c_master_s *i2c, bool on)
{
  const uint8_t controls = AW9523_WF_3V3 | AW9523_WF_PWRKEY;
  uint8_t mode;
  uint8_t out;
  int ret;

  if (i2c == NULL)
    {
      return -EINVAL;
    }

  ret = aw9523_lock();
  if (ret < 0)
    {
      return ret;
    }

  ret = aw9523_verify_id_locked(i2c, SF57_AW9523_ADDR);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_read_reg(i2c, SF57_AW9523_ADDR, AW9523_REG_LEDMODE1, &mode);
  if (ret < 0)
    {
      goto out;
    }

  syslog(LOG_INFO, "SF57 WiFi: AW9523 GPIO mode1=%02x\n", mode);

  /* Configure only Wi-Fi bits; other pins drive display/touch controls. */

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                  AW9523_WF_PWRKEY, 0);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_LEDMODE1,
                                  controls | AW9523_WF_ANT,
                                  controls | AW9523_WF_ANT);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_CFG1,
                                  controls | AW9523_WF_ANT, 0);
  if (ret < 0)
    {
      goto out;
    }

  nxsig_usleep(10000);
  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                  AW9523_WF_3V3, 0);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                  AW9523_WF_ANT, 0);
  if (ret < 0 || !on)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT0,
                                  AW9523_WF_WAKE, 0);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_LEDMODE0,
                                  AW9523_WF_WAKE, AW9523_WF_WAKE);
  if (ret < 0)
    {
      goto out;
    }

  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_CFG0,
                                  AW9523_WF_WAKE, 0);
  if (ret < 0)
    {
      goto out;
    }

  nxsig_usleep(10000);
  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                  AW9523_WF_3V3, AW9523_WF_3V3);
  if (ret < 0)
    {
      goto out;
    }

  nxsig_usleep(10000);
  ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                  AW9523_WF_PWRKEY, AW9523_WF_PWRKEY);
  if (ret < 0)
    {
      goto out;
    }

  nxsig_usleep(200000);
  ret = aw9523_read_reg(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1, &out);
  if (ret == OK)
    {
      syslog(LOG_INFO, "SF57 WiFi: power output1=%02x\n", out);
    }

out:
  if (ret < 0)
    {
      aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                controls, 0);
    }

  aw9523_unlock();
  return ret;
}
#endif /* CONFIG_SF57_WIFI */

#ifdef CONFIG_SF57_LCD_AUDIO
/* DevKit-LCD V1.0 and V1.1, sheets 7, 8 and 10. P0.4 and P0.5 have
 * external pull-downs. Set the output latch low before enabling push-pull.
 * The panel and Wi-Fi share this expander, so never write a whole port.
 */

#define LCD_MIC_EN     4u
#define LCD_AMP_EN     5u
#define AW9523_GCR     0x11u
#define AW9523_P0_PUSH (1u << 4)

static struct i2c_master_s *g_audio_i2c;

int sf57_lcd_audio_power(unsigned int pin, bool on)
{
  if (!g_audio_i2c || (pin != LCD_MIC_EN && pin != LCD_AMP_EN))
    {
      return -EINVAL;
    }

  uint8_t mask = 1u << pin;
  int ret;
  for (unsigned int i = 0; i < 3; i++)
    {
      ret = aw9523_update_bits(g_audio_i2c, SF57_AW9523_ADDR,
                                AW9523_REG_OUT0, mask, on ? mask : 0);
      if (ret == OK) break;
      nxsig_usleep(1000);
    }

  return ret;
}

static int lcd_audio_setup(struct i2c_master_s *i2c)
{
  const uint8_t pins = (1u << LCD_AMP_EN) | (1u << LCD_MIC_EN);
  int ret = aw9523_lock();
  if (ret < 0) return ret;

  ret = aw9523_verify_id_locked(i2c, SF57_AW9523_ADDR);
  if (ret == OK)
    ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR,
                                      AW9523_REG_OUT0, pins, 0);
  if (ret == OK)
    ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR,
                                      AW9523_REG_LEDMODE0, pins, pins);
  if (ret == OK)
    ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR,
                                      AW9523_GCR, AW9523_P0_PUSH, AW9523_P0_PUSH);
  if (ret == OK)
    ret = aw9523_update_bits_locked(i2c, SF57_AW9523_ADDR,
                                      AW9523_REG_CFG0, pins, 0);
  aw9523_unlock();
  if (ret < 0) return ret;
  g_audio_i2c = i2c;
  return sf57_audio_initialize(LCD_AMP_EN, LCD_MIC_EN);
}
#endif

int board_app_initialize(uintptr_t arg)
{
  int ret;
#ifdef CONFIG_BOARDCTL_RESET_CAUSE
  sf57_reset_capture();
#endif
#ifdef CONFIG_SF57_GPDMA
  sf57_dma_initialize();
#endif
#ifdef CONFIG_SF57_ONESHOT
  FAR struct oneshot_lowerhalf_s *timer = sf57_oneshot_initialize();
  ret = timer ? oneshot_register("/dev/oneshot", timer) : -ENODEV;
  if (ret < 0) syslog(LOG_ERR, "SF57 oneshot: %d\n", ret);
#endif
#if defined(CONFIG_SF57_I2C1) || defined(CONFIG_SF57_WIFI) || defined(CONFIG_SF57_SDCARD)
  FAR struct i2c_master_s *i2c = NULL;
#endif
#ifdef CONFIG_SF57_TIMER
  ret = sf57_timer_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 timers: init failed %d\n", ret);
#endif
#ifdef CONFIG_SF57_GPADC
  ret = sf57_adc_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 GPADC: init failed %d\n", ret);
#endif
#ifdef CONFIG_SF57_TSEN
  ret = sf57_tsen_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 TSEN: init failed %d\n", ret);
#endif
#ifdef CONFIG_SF57_WDT1
  ret = sf57_wdt1_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 WDT1: init failed %d\n", ret);
#endif
#ifdef CONFIG_SF57_WDT
  ret = sf57_wdt_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 WDT: init failed %d\n", ret);
#endif
#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
  ret = sf57_rtc_initialize();
  if (ret < 0) syslog(LOG_ERR, "SF57 RTC device: %d\n", ret);
#endif
#ifdef CONFIG_SF57_CPUFREQ
  ret = sf57_cpufreq_register();
  if (ret < 0) syslog(LOG_ERR, "SF57 cpufreq: %d\n", ret);
#endif

#if CONFIG_MM_REGIONS > 1
  size_t bytes;
  int status = sf57_psram_result(&bytes);
#ifdef CONFIG_SF57_PSRAM_FULL_TEST
  syslog(LOG_INFO, "SF57: PSRAM full test %u bytes, status %d\n",
         (unsigned int)bytes, status);
#else
  syslog(LOG_INFO, "SF57: PSRAM sample %u bytes across %u MiB, status %d\n",
         (unsigned int)bytes, SF57_PSRAM_SIZE / (1024u * 1024u), status);
#endif
#endif
#ifdef CONFIG_SF57_EPD_AUDIO
  /* V1.1 sheet 8: NS4150B CTRL and dual microphone LDO enable. */

  ret = sf57_audio_initialize(54, 57);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 EPD: audio setup failed %d\n", ret);
    }
#endif
#ifdef CONFIG_FS_PROCFS
  ret = nx_mount(NULL, "/proc", "procfs", 0, NULL);
  if (ret < 0 && ret != -EBUSY)
    {
      syslog(LOG_ERR, "SF57 procfs: mount failed %d\n", ret);
    }
#endif
#ifdef CONFIG_SF57_NOR
  ret = sf57_nor_register("/dev/nor-data");
#  ifdef CONFIG_FS_LITTLEFS
  if (ret == OK)
    {
      /* Existing volumes mount directly. Inspect the full partition on
       * a failed mount, and format exclusively erased media. */
      ret = nx_mount("/dev/nor-data", "/data", "littlefs", 0, NULL);
      if (ret < 0)
        {
          bool blank = false;
          int probe = sf57_nor_is_blank(&blank);
          if (probe < 0)
            {
              syslog(LOG_WARNING, "SF57: NOR blank check returned %d\n", probe);
              ret = probe;
            }
          else if (blank)
            {
              ret = nx_mount("/dev/nor-data", "/data", "littlefs", 0,
                             "autoformat");
              if (ret == OK)
                syslog(LOG_INFO, "SF57: created empty /data filesystem\n");
            }
          else
            {
              syslog(LOG_WARNING,
                     "SF57: preserved nonblank data partition, mount failed %d\n",
                     ret);
            }
        }
    }
#  endif
  if (ret < 0)
    syslog(LOG_WARNING, "SF57: NOR data setup returned %d\n", ret);
#endif
#if !defined(CONFIG_SF57_BOARD_EPD) && defined(CONFIG_SF57_GPIO) && \
    (!defined(CONFIG_SF57_BOARD_INPUT) || \
    defined(CONFIG_SF57_BOARD_IO))
  /* Expansion header J3 pins 26/28 (skip when used as USART1 RTS/CTS). */
#  if !defined(CONFIG_USART1_IFLOWCONTROL) && !defined(CONFIG_USART1_OFLOWCONTROL)
  ret = sf57_gpio_register(41, GPIO_OUTPUT_PIN, false);
  if (ret < 0) syslog(LOG_ERR, "SF57 GPIO41: register failed %d\n", ret);
  ret = sf57_gpio_register(42, GPIO_INTERRUPT_BOTH_PIN, false);
  if (ret < 0) syslog(LOG_ERR, "SF57 GPIO42: register failed %d\n", ret);
#  endif
#endif

#ifdef CONFIG_SF57_I2C1
  i2c = sf57_i2c_initialize(1);
  if (i2c == NULL)
    {
      syslog(LOG_ERR, "SF57 I2C1: init failed\n");
    }
#  ifdef CONFIG_I2C_DRIVER
  else if ((ret = i2c_register(i2c, 1)) < 0)
    {
      /* The controller is still usable by board clients. */
      syslog(LOG_ERR, "SF57 I2C1: register failed %d\n", ret);
    }
#  endif
#endif

#ifdef CONFIG_SF57_BOARD_DISPLAY
  ret = i2c ? board_lcd_initialize() : -ENODEV;
#  ifdef CONFIG_LCD_DEV
  if (ret == OK)
    {
      ret = lcddev_register(0);
    }
#  endif
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 display: initialization failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_LCD_AUDIO
  ret = i2c ? lcd_audio_setup(i2c) : -ENODEV;
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 LCD: audio setup failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_BOARD_INPUT
  ret = sf57_input_initialize(i2c);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 input: initialization failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_BOARD_BLUETOOTH
  ret = i2c ? sf57_board_bluetooth(i2c) : -ENODEV;
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 BT: registration failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_EPD_DISPLAY
  ret = sf57_epd_initialize(i2c);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 EPD: framebuffer setup failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_EPD_INPUT
  ret = sf57_epd_input_initialize();
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 EPD: input setup failed %d\n", ret);
    }
#endif

#ifdef CONFIG_SF57_I2C2
  {
    FAR struct i2c_master_s *bus = sf57_i2c_initialize(2);
    if (bus == NULL)
      {
        syslog(LOG_ERR, "SF57 I2C2: init failed\n");
      }
#  ifdef CONFIG_I2C_DRIVER
    else if ((ret = i2c_register(bus, 2)) < 0)
      {
        syslog(LOG_ERR, "SF57 I2C2: register failed %d\n", ret);
      }
#  endif
  }
#endif

#ifdef CONFIG_SF57_I2C3
  {
    FAR struct i2c_master_s *bus = sf57_i2c_initialize(3);
    if (bus == NULL)
      {
        syslog(LOG_ERR, "SF57 I2C3: init failed\n");
      }
#  ifdef CONFIG_I2C_DRIVER
    else if ((ret = i2c_register(bus, 3)) < 0)
      {
        syslog(LOG_ERR, "SF57 I2C3: register failed %d\n", ret);
      }
#  endif
  }
#endif

#ifdef CONFIG_SF57_I2C4
  {
    FAR struct i2c_master_s *bus = sf57_i2c_initialize(4);
    if (bus == NULL)
      {
        syslog(LOG_ERR, "SF57 I2C4: init failed\n");
      }
#  ifdef CONFIG_I2C_DRIVER
    else if ((ret = i2c_register(bus, 4)) < 0)
      {
        syslog(LOG_ERR, "SF57 I2C4: register failed %d\n", ret);
      }
#  endif
  }
#endif

#ifdef CONFIG_SF57_SPI1
  {
    FAR struct spi_dev_s *spi = sf57_spi_initialize(1);
    if (spi == NULL)
      {
        syslog(LOG_ERR, "SF57 SPI1: init failed\n");
      }
#  ifdef CONFIG_SPI_DRIVER
    else if ((ret = spi_register(spi, 1)) < 0)
      {
        syslog(LOG_ERR, "SF57 SPI1: register failed %d\n", ret);
      }
#  endif
  }
#endif

#ifdef CONFIG_SF57_SPI2
  {
    FAR struct spi_dev_s *spi = sf57_spi_initialize(2);
    if (spi == NULL)
      {
        syslog(LOG_ERR, "SF57 SPI2: init failed\n");
      }
#  ifdef CONFIG_SPI_DRIVER
    else if ((ret = spi_register(spi, 2)) < 0)
      {
        syslog(LOG_ERR, "SF57 SPI2: register failed %d\n", ret);
      }
#  endif
  }
#endif

#if defined(CONFIG_SF57_WIFI)
  {
#ifdef CONFIG_SF57_BOARD_EPD
    ret = sf57_epd_wifi_power(true);
#else
    ret = i2c ? sf57_wifi_power(i2c, true) : -ENODEV;
#endif
    if (ret < 0)
      {
        syslog(LOG_ERR, "SF57 WiFi: power-on failed %d\n", ret);
      }
    else
      {
#if defined(CONFIG_SF57_WIFI_PROBE)
        ret = sf57_wifi_probe();
        syslog(LOG_INFO, "SF57 WiFi: probe result %d\n", ret);
#endif
#if defined(CONFIG_SF57_WIFI_AIC)
        ret = sf57_aicwifi_initialize();
        syslog(ret < 0 ? LOG_ERR : LOG_INFO,
               "SF57 WiFi: AIC host init %d\n", ret);
#endif
      }
  }
#endif

#ifdef CONFIG_SF57_SDCARD
#ifdef CONFIG_SF57_BOARD_EPD
  ret = sf57_tf_initialize(NULL);
#else
  ret = i2c ? sf57_tf_initialize(i2c) : -ENODEV;
#endif
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 TF slot setup returned %d\n", ret);
    }
#endif

#ifdef CONFIG_CDCACM
  {
    FAR void *usbhandle = NULL;

    ret = cdcacm_initialize(0, &usbhandle);
    if (ret < 0)
      {
        syslog(LOG_ERR, "SF57 USB: cdcacm_initialize failed %d\n", ret);
      }
  }
#elif defined(CONFIG_USBADB)
  {
    FAR void *adbhandle = usbdev_adb_initialize();

    if (adbhandle == NULL)
      {
        syslog(LOG_ERR, "SF57 USB: usbdev_adb_initialize failed\n");
      }
    else
      {
        syslog(LOG_INFO, "SF57 USB: ADB device initialized\n");
      }
  }
#endif

  return OK;
}


#ifdef CONFIG_BOARDCTL_RESET_CAUSE
/* Only IWDT can request a whole-chip watchdog reset on the 57x.
 * Capture PMUC status before the peripheral drivers change wake sources.
 */

#define SF57_PMUC_BASE        0x500ca000u
#define SF57_PMUC_CR          (SF57_PMUC_BASE + 0x00u)
#define SF57_PMUC_WSR         (SF57_PMUC_BASE + 0x08u)
#define SF57_PMUC_WCR         (SF57_PMUC_BASE + 0x0cu)
#define SF57_REG32(a)         (*(volatile uint32_t *)(uintptr_t)(a))

#define SF57_PMUC_CR_HIBER_EN (1u << 2)
#define SF57_PMUC_CR_REBOOT   (1u << 3)
#define SF57_PMUC_WSR_RTC     (1u << 16)
#define SF57_PMUC_WSR_IWDT    (1u << 17)
#define SF57_PMUC_WSR_CHG     (1u << 25)
#define SF57_PMUC_WSR_SYSRST  (1u << 27)
#define SF57_PMUC_WSR_IWDTRST (1u << 28)
#define SF57_PMUC_WSR_LOWBAT  (1u << 29)
#define SF57_PMUC_WSR_PWRKEY  (1u << 30)
#define SF57_PMUC_WSR_PINS    0x000007ffu  /* PA33..42, PA24..27 */

static bool g_sf57_reset_captured;
static enum boardioc_reset_cause_e g_sf57_reset_cause;
static uint32_t g_sf57_reset_flag;

void sf57_reset_capture(void)
{
  uint32_t wsr;
  uint32_t cr;

  if (g_sf57_reset_captured)
    {
      return;
    }

  wsr = SF57_REG32(SF57_PMUC_WSR);
  cr = SF57_REG32(SF57_PMUC_CR);

  g_sf57_reset_captured = true;
  g_sf57_reset_flag = wsr;

  if ((wsr & (SF57_PMUC_WSR_IWDTRST | SF57_PMUC_WSR_IWDT)) != 0)
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_SYS_RWDT;
    }
  else if ((wsr & SF57_PMUC_WSR_LOWBAT) != 0)
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_SYS_BOR;
    }
  else if ((wsr & SF57_PMUC_WSR_PINS) != 0)
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_PIN;
      g_sf57_reset_flag = wsr & SF57_PMUC_WSR_PINS;
    }
  else if ((wsr & SF57_PMUC_WSR_SYSRST) != 0 ||
           (cr & SF57_PMUC_CR_REBOOT) != 0)
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_CORE_SOFT;
    }
  else if ((cr & SF57_PMUC_CR_HIBER_EN) != 0 ||
           (wsr & (SF57_PMUC_WSR_RTC | SF57_PMUC_WSR_CHG |
                   SF57_PMUC_WSR_PWRKEY)) != 0)
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_LOWPOWER;
    }
  else
    {
      g_sf57_reset_cause = BOARDIOC_RESETCAUSE_SYS_CHIPPOR;
    }

  /* Clear the sticky sources now that they have been snapshotted. */

  if (wsr != 0)
    {
      SF57_REG32(SF57_PMUC_WCR) = wsr;
    }

  SF57_REG32(SF57_PMUC_CR) = cr & ~(SF57_PMUC_CR_HIBER_EN |
                                    SF57_PMUC_CR_REBOOT);
}

int board_reset_cause(FAR struct boardioc_reset_cause_s *cause)
{
  if (cause == NULL)
    {
      return -EINVAL;
    }

  sf57_reset_capture();

  cause->cause = g_sf57_reset_cause;
  cause->flag = g_sf57_reset_flag;
  return OK;
}
#endif /* CONFIG_BOARDCTL_RESET_CAUSE */


#ifdef CONFIG_BOARDCTL_RESET
int board_reset(int status)
{
  (void)status;
  up_systemreset();
}
#endif
