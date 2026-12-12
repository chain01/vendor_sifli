/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 DevKit bus diagnostics. Use only configured devices. */

#include <nuttx/config.h>
#include <nuttx/i2c/i2c_master.h>
#include <arch/chip/peripherals.h>
#include <arch/chip/sf57_bus.h>
#include <arch/board/board.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int uart_test(const char *path)
{
  uint8_t tx[SF57_UART_DMA_MAX];
  uint8_t rx[SF57_UART_DMA_MAX];
  struct sf57_uart_dma_s req =
    {
      .tx = tx, .rx = rx, .len = sizeof(tx), .timeout_ms = 1500
    };
  int fd = open(path, O_RDWR | O_NONBLOCK);
  int ret;

  if (fd < 0) return -errno;

  /* Printable bytes only. The frame contains no line terminator or
   * terminal controls, even if an echo arrives after the timeout.
   */

  memcpy(tx, "SF57DMA:", 8);
  for (size_t i = 8; i < sizeof(tx); i++)
    {
      tx[i] = 'A' + ((i * 17 + i / 11) % 26);
    }

  ret = ioctl(fd, SF57IOC_UART_DMA, (unsigned long)(uintptr_t)&req);
  if (ret < 0) ret = -errno;
  close(fd);
  if (ret == 0 && (req.tx_done != sizeof(tx) || req.rx_done != sizeof(rx) ||
                   memcmp(tx, rx, sizeof(tx))))
    {
      ret = -EIO;
    }

  printf("\nUART DMA %s tx=%u rx=%u isr=%08lx compare=%d\n",
         path, req.tx_done, req.rx_done, (unsigned long)req.isr, ret == 0);
  return ret;
}

#ifdef CONFIG_SF57_I2C
static int i2c_status(void)
{
  int found = 0;
  for (int bus = 1; bus <= 4; bus++)
    {
      struct sf57_i2c_stats_s s;
      int ret = sf57_i2c_stats(bus, &s);
      if (ret == -ENODEV) continue;
      if (ret < 0) return ret;
      printf("I2C%d transfers=%lu errors=%lu nack=%lu arb=%lu timeout=%lu "
             "last=%d addr=0x%02x read=%u byte=%d hz=%lu sr=%08lx lines=%u\n",
             bus, (unsigned long)s.transfers, (unsigned long)s.errors,
             (unsigned long)s.nack, (unsigned long)s.arbitration,
             (unsigned long)s.timeout, s.result, s.address, s.read, s.byte,
             (unsigned long)s.hz, (unsigned long)s.sr, s.lines);
      found++;
    }

  return found ? 0 : -ENODEV;
}

#if defined(CONFIG_SF57_EPD_INPUT) || \
    (!defined(CONFIG_SF57_BOARD_EPD) && defined(CONFIG_SF57_I2C1))
static int read_id(int bus, uint8_t addr, uint8_t reg, uint8_t expected,
                   unsigned int hz, unsigned int rounds)
{
  struct i2c_master_s *dev = sf57_i2c_initialize(bus);
  uint8_t value;
  struct i2c_msg_s m[] =
    {
      {.frequency = hz, .addr = addr, .flags = I2C_M_NOSTOP,
       .buffer = &reg, .length = 1},
      {.frequency = hz, .addr = addr, .flags = I2C_M_READ,
       .buffer = &value, .length = 1},
    };

  if (!dev) return -ENODEV;
  for (unsigned int i = 0; i < rounds; i++)
    {
      int ret = I2C_TRANSFER(dev, m, 2);
      if (ret < 0) return ret;
      if (value != expected) return -EIO;
    }

  printf("I2C%d addr=0x%02x reg=0x%02x id=0x%02x hz=%u count=%u\n",
         bus, addr, reg, expected, hz, rounds);
  return 0;
}
#endif

static int i2c_test(unsigned int rounds)
{
  if (!rounds || rounds > 1000) return -EINVAL;
#if defined(CONFIG_SF57_BOARD_EPD) && defined(CONFIG_SF57_EPD_INPUT)
  return read_id(2, 0x38, 0xa3, 0x54, CONFIG_SF57_I2C2_FREQ, rounds);
#elif !defined(CONFIG_SF57_BOARD_EPD) && defined(CONFIG_SF57_I2C1)
  int ret = read_id(1, SF57_AW9523_ADDR, 0x10, 0x23, 100000, rounds);
  if (ret < 0) return ret;
  return read_id(1, SF57_AW9523_ADDR, 0x10, 0x23, 400000, rounds);
#else
  return -ENODEV;
#endif
}

#ifdef CONFIG_I2C_RESET
static int i2c_reset_test(void)
{
#ifdef CONFIG_SF57_BOARD_EPD
  const int bus = 2;
#else
  const int bus = 1;
#endif
  int ret = i2c_test(1);
  if (ret < 0) return ret;

  /* The driver rechecks both wires and the controller's busy flags
   * under its bus lock before requesting any reset clocks.
   */
  struct i2c_master_s *dev = sf57_i2c_initialize(bus);
  if (!dev) return -ENODEV;
  ret = I2C_RESET(dev);
  printf("I2C%d reset ret=%d\n", bus, ret);
  if (ret < 0) return ret;
  return i2c_test(1);
}
#endif
#endif

#ifdef CONFIG_SF57_SPI
static int spi_test(int bus, bool wire, unsigned int hz)
{
  /* The 16-bit case crosses the 256-byte DMA chunk boundary. CS stays
   * high. A wire test uses a jumper from DIO to the separate DI pin.
   */

  uint16_t tx[133];
  uint16_t rx[133];
  unsigned int cases = 0;
  static const unsigned int sizes[] = {7, 32, 133};
  struct sf57_spi_stats_s before;
  struct sf57_spi_stats_s after;
  int status = sf57_spi_stats(bus, &before);
  if (status < 0) return status;

  for (unsigned i = 0; i < 133; i++) tx[i] = i * 197u + 0x35a6u;
  for (int mode = 0; mode < 4; mode++)
    {
      for (int bits = 8; bits <= 16; bits += 8)
        {
          for (int i = 0; i < 3; i++)
            {
              unsigned int n = sizes[i];
              memset(rx, 0, sizeof(rx));
              int ret = wire ? sf57_spi_wire(bus, hz, mode, bits, tx, rx, n) :
                               sf57_spi_loopback(bus, hz, mode, bits, tx, rx, n);
              unsigned int len = n * (bits / 8);
              if (ret < 0 || memcmp(tx, rx, len))
                {
                  const uint8_t *t = (const uint8_t *)tx;
                  const uint8_t *r = (const uint8_t *)rx;
                  unsigned int k = 0;
                  while (k < len && t[k] == r[k]) k++;
                  printf("SPI%d %s hz=%u mode=%d bits=%d words=%u ret=%d "
                         "offset=%u tx=%02x rx=%02x head=%04x/%04x\n",
                         bus, wire ? "wire" : "DIO", hz, mode, bits, n, ret, k,
                         k < len ? t[k] : 0, k < len ? r[k] : 0, tx[0], rx[0]);
                  printf("SPI rx:");
                  for (unsigned j = 0; j < len && j < 32; j++)
                    {
                      printf(" %02x", r[j]);
                    }
                  putchar('\n');
                  return ret < 0 ? ret : -EIO;
                }
              cases++;
            }
        }
    }

  status = sf57_spi_stats(bus, &after);
  if (status < 0) return status;
  unsigned int pio = after.pio_words - before.pio_words;
  unsigned int dma = after.dma_words - before.dma_words;
  unsigned int chunks = after.dma_chunks - before.dma_chunks;
  printf("SPI%d %s loopback hz=%u modes=0..3 bits=8/16 cases=%u "
         "pio_words=%u dma_words=%u chunks=%u\n",
         bus, wire ? "wire" : "DIO", hz, cases, pio, dma, chunks);
  /* Reject contention, including silent PIO fallback during a DMA test. */
  if (after.dma_enabled)
    {
      if (pio != 8 * 7 || dma != 8 * (32 + 133) || chunks != 4 * 5)
        return -EAGAIN;
    }
  else if (pio != 8 * (7 + 32 + 133) || dma || chunks) return -EAGAIN;
  return 0;
}
#endif

int main(int argc, char **argv)
{
  int ret;
  if (argc == 2 && !strcmp(argv[1], "uart"))
    {
      ret = uart_test("/dev/ttyS0");
    }
#if defined(CONFIG_SF57_USART2) && defined(CONFIG_USART1_SERIAL_CONSOLE)
  else if (argc == 2 && !strcmp(argv[1], "uart2"))
    {
      ret = uart_test("/dev/ttyS1");
    }
#endif
#ifdef CONFIG_SF57_I2C
#  ifdef CONFIG_I2C_RESET
  else if (argc == 2 && !strcmp(argv[1], "i2c-reset"))
    {
      ret = i2c_reset_test();
    }
#  endif
  else if (argc == 2 && !strcmp(argv[1], "status"))
    {
      ret = i2c_status();
    }
  else if ((argc == 2 || argc == 3) && !strcmp(argv[1], "i2c"))
    {
      char *end = NULL;
      unsigned long count = argc == 3 ? strtoul(argv[2], &end, 10) : 8;
      ret = (end && *end) || count > 1000 ? -EINVAL : i2c_test(count);
    }
#endif
#ifdef CONFIG_SF57_SPI
  else if ((argc == 2 || argc == 3) &&
           (!strcmp(argv[1], "spi1") || !strcmp(argv[1], "spi2") ||
            !strcmp(argv[1], "spi1-wire") || !strcmp(argv[1], "spi2-wire")))
    {
      unsigned int mhz = argc == 2 || !strcmp(argv[2], "6") ? 6 :
                         !strcmp(argv[2], "1") ? 1 : !strcmp(argv[2], "12") ? 12 : 0;
      ret = mhz ? spi_test(argv[1][3] - '0', argv[1][4] != 0, mhz * 1000000)
                : -EINVAL;
    }
#endif
  else
    {
      puts("busctl uart"
#if defined(CONFIG_SF57_USART2) && defined(CONFIG_USART1_SERIAL_CONSOLE)
           " | uart2"
#endif
#ifdef CONFIG_SF57_I2C
           " | i2c [1..1000] | status"
#  ifdef CONFIG_I2C_RESET
           " | i2c-reset"
#  endif
#endif
#ifdef CONFIG_SF57_SPI1
           " | spi1[-wire] [1|6|12]"
#endif
#ifdef CONFIG_SF57_SPI2
           " | spi2[-wire] [1|6|12]"
#endif
          );
      return 1;
    }

  printf("busctl %s %s ret=%d\n", argv[1], ret < 0 ? "FAIL" : "PASS", ret);
  return ret < 0;
}
