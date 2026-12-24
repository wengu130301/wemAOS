/* 主机单测：Wi-Fi / SIM 假模式 API（P3_WIFI_FAKE / P3_CELL_FAKE） */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long i64; typedef signed int s32;
#include "../net/crypto.h"
#include "../net/wifi.h"
#include "../net/cell.h"

static int fails = 0;
static void ok(const char *n, int cond) {
  printf("[%s] %s\n", cond ? " OK " : "FAIL", n);
  if (!cond) fails++;
}

int main(void) {
  setenv("P3_WIFI_FAKE", "1", 1);
  setenv("P3_CELL_FAKE", "1", 1);
  wf_init();
  ok("fake aps", g_wf.naps >= 2);
  int n = wf_scan();
  ok("scan count", n >= 2);
  ok("ssid set", g_wf.aps[0].ssid[0] != 0);
  int r = wf_connect("Home-5G", "password1");
  ok("connect wpa2 fake", r == 0 && g_wf.connected == 1);
  ok("handshake flag", g_wf.handshake_done == 1);
  r = wf_connect("x", "123");
  ok("reject short pass", r != 0);
  r = wf_connect("Cafe_WiFi", "");
  ok("connect open", r == 0);
  wf_disconnect();
  ok("disconnected", g_wf.connected == 0);

  cl_init();
  ok("fake modem", g_cl.modem_up == 1 && g_cl.sim_ready == 1);
  ok("carrier", strstr(g_cl.carrier, "移动") != 0 || strstr(g_cl.carrier, "Mobile") != 0);
  cl_set_apn("3gnet");
  ok("apn set", strcmp(g_cl.apn, "3gnet") == 0);
  r = cl_dial();
  ok("cell dial", r == 0 && g_cl.connected == 1);
  cl_disconnect();
  ok("cell disc", g_cl.connected == 0);

  /* WPA2 PMK 再验一次 */
  u8 pmk[32];
  nc_pbkdf2_sha1((const u8*)"password", 8, (const u8*)"IEEE", 4, 4096, pmk, 32);
  ok("pmk ieee", pmk[0] == 0xf4 && pmk[1] == 0x2c);

  printf("RESULT %s fails=%d\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 1 : 0;
}
