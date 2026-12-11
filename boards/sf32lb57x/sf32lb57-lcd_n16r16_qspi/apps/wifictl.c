/****************************************************************************
 * vendor/sifli/.../apps/wifictl.c
 *
 * NSH controls for the SF32LB57 AIC8800 station adapter.
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <nuttx/compiler.h>
#include <arpa/inet.h>
#include <netutils/netlib.h>

#include <arch/chip/sdmmc2.h>
#include "aic8800_wifi.h"

#include "wifi_api.h"
#include "wifi_def.h"

#define WIFI_IFNAME "eth0"

static int show_address(void)
{
  struct in_addr address;
  struct in_addr gateway;
  int ret = netlib_get_ipv4addr(WIFI_IFNAME, &address);
  if (ret < 0)
    {
      printf("No IPv4 address on %s (%d)\n", WIFI_IFNAME, ret);
      return ret;
    }

  ret = netlib_get_dripv4addr(WIFI_IFNAME, &gateway);
  if (ret < 0)
    {
      memset(&gateway, 0, sizeof(gateway));
    }

  char address_text[INET_ADDRSTRLEN];
  char gateway_text[INET_ADDRSTRLEN];
  inet_ntop(AF_INET, &address, address_text, sizeof(address_text));
  inet_ntop(AF_INET, &gateway, gateway_text, sizeof(gateway_text));
  printf("IPv4=%s gateway=%s\n", address_text, gateway_text);
  return 0;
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

  return show_address();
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
  int ret;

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
      printf("Wi-Fi link=%s\n",
             sf57_wifi_sta_connected() ? "connected" : "disconnected");
      ret = show_address();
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
  else
    {
      printf("Usage: wifictl connect <ssid> | status | scan | disconnect\n");
      return 1;
    }

  return ret < 0 ? 1 : 0;
}
