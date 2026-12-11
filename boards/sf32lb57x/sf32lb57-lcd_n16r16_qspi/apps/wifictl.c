/****************************************************************************
 * vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/wifictl.c
 *
 * Interactive Wi-Fi station control utility for the AIC8800 module.
 ****************************************************************************/

#include <nuttx/config.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <arch/chip/sdmmc2.h>
#include "aic8800_wifi.h"
#include <netutils/netlib.h>

#include "wifi_api.h"

#define WIFI_IFNAME "eth0"

static int show_address(void)
{
  struct in_addr address;
  struct in_addr netmask;
  struct in_addr gateway;
  uint8_t mac[6];

  memset(&address, 0, sizeof(address));
  memset(&netmask, 0, sizeof(netmask));
  memset(&gateway, 0, sizeof(gateway));
  memset(mac, 0, sizeof(mac));

  netlib_get_ipv4addr(WIFI_IFNAME, &address);
  netlib_get_ipv4netmask(WIFI_IFNAME, &netmask);
  netlib_get_dripv4addr(WIFI_IFNAME, &gateway);
  if (netlib_getmacaddr(WIFI_IFNAME, mac) == 0)
    {
      printf("MAC=%02x:%02x:%02x:%02x:%02x:%02x\n",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }

  char address_text[INET_ADDRSTRLEN];
  char netmask_text[INET_ADDRSTRLEN];
  char gateway_text[INET_ADDRSTRLEN];
  inet_ntop(AF_INET, &address, address_text, sizeof(address_text));
  inet_ntop(AF_INET, &netmask, netmask_text, sizeof(netmask_text));
  inet_ntop(AF_INET, &gateway, gateway_text, sizeof(gateway_text));
  printf("IPv4=%s netmask=%s gateway=%s\n",
         address_text, netmask_text, gateway_text);
  return 0;
}

static int show_status(void)
{
  struct sf57_wifi_info_s bus;
  struct sf57_wifi_sta_info_s sta;
  bool connected = sf57_wifi_sta_connected();

  printf("Wi-Fi link=%s loglevel=%u\n",
         connected ? "connected" : "disconnected",
         sf57_wifi_get_log_level());

  if (sf57_wifi_get_info(&bus) == 0 && bus.ready)
    {
      printf("SDIO bus=%u-bit clock=%lu Hz VID=%04x PID=%04x\n",
             bus.width, (unsigned long)bus.clock, bus.vendor, bus.device);
    }

  if (connected && sf57_wifi_get_sta_info(&sta) == 0)
    {
      static const char *const fmt_names[] = { "802.11b/g", "802.11n/ac", "802.11ax" };
      const char *fmt = sta.format < 3 ? fmt_names[sta.format] : "unknown";
      printf("AP ssid=%s bssid=%02x:%02x:%02x:%02x:%02x:%02x freq=%uMHz band=%s mode=%s rssi=%ddBm maxrate=%luMbps\n",
             sta.ssid,
             sta.bssid[0], sta.bssid[1], sta.bssid[2],
             sta.bssid[3], sta.bssid[4], sta.bssid[5],
             sta.freq_mhz,
             sta.band ? "5G" : "2.4G",
             fmt,
             (int)sta.rssi,
             (unsigned long)(sta.max_rate_bps / 1000000u));
    }

  return show_address();
}

static int read_password(char *password, size_t capacity)
{
  struct termios original;
  struct termios hidden;
  size_t used = 0;
  int ret = -E2BIG;

  if (capacity < 2)
    {
      return -EINVAL;
    }

  if (tcgetattr(STDIN_FILENO, &original) < 0)
    {
      return -errno;
    }

  hidden = original;
  hidden.c_lflag &= ~ECHO;
  printf("Password: ");
  fflush(stdout);

  ret = tcsetattr(STDIN_FILENO, TCSANOW, &hidden);
  if (ret < 0)
    {
      return -errno;
    }

  ret = -E2BIG;
  while (used + 1 < capacity)
    {
      char byte;
      ssize_t count = read(STDIN_FILENO, &byte, 1);
      if (count != 1)
        {
          ret = count < 0 ? -errno : -EIO;
          break;
        }

      if (byte == '\r' || byte == '\n')
        {
          ret = 0;
          break;
        }

      password[used++] = byte;
    }

  if (tcsetattr(STDIN_FILENO, TCSANOW, &original) < 0 && ret == 0)
    {
      ret = -errno;
    }

  printf("\n");
  password[used] = '\0';
  return ret;
}

static int connect_station(char *ssid, char *password)
{
  int ret;

  ret = sf57_wifi_sta_connect(ssid, password, 120000);
  if (password != NULL)
    {
      memset(password, 0, strlen(password));
    }

  if (ret < 0)
    {
      printf("Wi-Fi connection failed (%d)\n", ret);
      return ret;
    }

  printf("Connected to %s\n", ssid);

  ret = netlib_ifup(WIFI_IFNAME);
  if (ret < 0)
    {
      printf("Network interface setup failed (%d)\n", ret);
      return ret;
    }

  printf("Requesting DHCP lease on %s\n", WIFI_IFNAME);
  ret = netlib_obtain_ipv4addr(WIFI_IFNAME);
  if (ret < 0)
    {
      printf("DHCP failed (%d)\n", ret);
      return ret;
    }

  return show_status();
}

static int scan_networks(void)
{
  static wifi_ap_list_t results;
  unsigned int count;

  int ret = sf57_wifi_sta_scan();
  if (ret < 0)
    {
      printf("Wi-Fi scan failed (%d)\n", ret);
      return ret;
    }

  memset(&results, 0, sizeof(results));
  aic_wifi_getscan(&results);
  count = results.ap_count;
  if (count > MAX_AP_COUNT)
    {
      count = MAX_AP_COUNT;
    }

  for (unsigned int i = 0; i < count; i++)
    {
      wifi_ap_info_t *ap = &results.ap_info[i];
      printf("%s channel=%u rssi=%d\n", ap->ssid, ap->channel,
             (int8_t)ap->rssi);
    }

  printf("Found %u access points\n", count);
  return 0;
}

int main(int argc, FAR char *argv[])
{
  int ret = 0;

  if (argc == 3 && strcmp(argv[1], "connect") == 0)
    {
      char password[64] = {0};
      ret = read_password(password, sizeof(password));
      if (ret == 0)
        {
          ret = connect_station(argv[2], password);
        }

      volatile char *wipe = password;
      for (size_t i = 0; i < sizeof(password); i++)
        {
          wipe[i] = 0;
        }
    }
  else if (argc == 2 && strcmp(argv[1], "status") == 0)
    {
      ret = show_status();
    }
  else if (argc == 2 && strcmp(argv[1], "scan") == 0)
    {
      ret = scan_networks();
    }
  else if (argc == 2 && strcmp(argv[1], "disconnect") == 0)
    {
      ret = sf57_wifi_sta_disconnect();
      netlib_ifdown(WIFI_IFNAME);
      printf("Wi-Fi disconnected\n");
    }
  else if ((argc == 2 || argc == 3) && strcmp(argv[1], "loglevel") == 0)
    {
      if (argc == 3)
        {
          sf57_wifi_set_log_level((unsigned int)strtoul(argv[2], NULL, 0));
        }

      printf("AIC8800 loglevel=%u (0=NONE 1=CRT 2=ERR 3=WRN 4=INF 5=VRB)\n",
             sf57_wifi_get_log_level());
    }
  else if (argc == 2 && strcmp(argv[1], "bustest") == 0)
    {
      ret = sf57_wifi_bus_test();
      printf("SDIO bus test %s (%d)\n", ret == 0 ? "PASS" : "FAIL", ret);
    }
  else
    {
      printf("Usage: wifictl connect <ssid> | status | scan | disconnect | loglevel [0..5] | bustest\n");
      return 1;
    }

  return ret < 0 ? 1 : 0;
}
