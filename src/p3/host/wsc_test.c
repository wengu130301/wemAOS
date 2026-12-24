/* Host-only WSC transport test. socketpair emulates the USB bulk endpoint;
 * it is not a phone fallback. Build alongside sim.c per its header. */
#define main sim_program_main
#include "sim.c"
#undef main

static int wsc_failures;
#define WCK(cond, name) do { if (cond) printf("PASS %s\n", name); else { printf("FAIL %s\n", name); wsc_failures++; } } while (0)

static int wsc_tx(const char *s) {
  int n = (int)strlen(s);
  if (n_send_wait(g_wsc_test_peer, s, n, 500) != n) return -1;
  if (n_send_wait(g_wsc_test_peer, "\n", 1, 500) != 1) return -1;
  wsc_poll(); /* parse request and queue response */
  wsc_poll(); /* flush queued response */
  return 0;
}
static int wsc_rx(char type[8], char *data, int cap) {
  char line[128]; int n = 0;
  for (;;) {
    unsigned char c;
    int r = n_recv_wait(g_wsc_test_peer, &c, 1, 500);
    if (r != 1) return -1;
    if (c == '\n') { line[n] = 0; break; }
    if (c != '\r') { if (n >= 127) return -1; line[n++] = (char)c; }
  }
  int len = 0;
  if (sscanf(line, "WSC1 %7s %d", type, &len) != 2 || len < 0 || len > 16000 || len >= cap) return -1;
  int off = 0;
  while (off < len) {
    int r = n_recv_wait(g_wsc_test_peer, data + off, len - off, 500);
    if (r <= 0) return -1;
    off += r;
  }
  data[len] = 0;
  return len;
}
/* Mirror the checks Linux 4.9 f_fs.c performs: v1 descs head, fs/hs counts are
 * descriptor counts, no config descriptor allowed, interface + 2 bulk
 * endpoints per speed, NUL-terminated byte strings (magic 2). */
static int wsc_ffs_abi_ok(void) {
  struct wsc_descs_blob d;
  struct wsc_strings_blob s;
  wsc_fill_descs(&d);
  wsc_fill_strings(&s);
  if (sizeof(d) != 62 || sizeof(s) != 29) return 0;
  if (d.magic != 1 || d.length != 62 || d.fs_count != 3 || d.hs_count != 3) return 0;
  const u8 *blob = (const u8 *)&d;
  const u8 *p = blob + 16;
  const u8 *end = blob + 62;
  int total_desc = 0, total_ep = 0;
  for (int sp = 0; sp < 2; sp++) {
    u32 cnt = sp ? d.hs_count : d.fs_count;
    u16 want = (u16)(sp ? 512 : 64);
    int epi = 0;
    for (u32 i = 0; i < cnt; i++) {
      if (p + 2 > end) return 0;
      u8 len = p[0], type = p[1];
      if (len < 2 || p + len > end) return 0;
      if (type == 4) { /* USB_DT_INTERFACE */
        if (len != 9 || p[4] != 2 || p[8] != 1) return 0;
      } else if (type == 5) { /* USB_DT_ENDPOINT */
        if (len != 7 || p[3] != 2) return 0; /* bulk */
        u8 addr = p[2];
        u16 maxp = (u16)(p[4] | (p[5] << 8));
        if (epi == 0 && addr != 0x01) return 0; /* ep1 OUT */
        if (epi == 1 && addr != 0x82) return 0; /* ep2 IN */
        if (epi > 1 || maxp != want) return 0;
        epi++; total_ep++;
      } else {
        return 0; /* config/string/etc are rejected by FunctionFS */
      }
      p += len; total_desc++;
    }
    if (epi != 2) return 0;
  }
  if (p != end || total_ep != 4 || total_desc != 6) return 0;
  if (s.magic != 2 || s.length != 29 || s.str_count != 1 || s.lang_count != 1) return 0;
  if (s.lang != 0x0409 || strcmp(s.name, "wemAOS WSC") != 0) return 0;
  return 1;
}
int main(void) {
  char type[8], data[16400];
  WCK(wsc_ffs_abi_ok(), "FunctionFS descriptors+strings match kernel ABI");
  wsc_stop();
  for (int i = 0; i < 6; i++) g_wsc_token[i] = (char)('1' + i);
  g_wsc_token[6] = 0;
  WCK(wsc_start() == 0, "wsc starts on emulated raw endpoint");
  WCK(wsc_tx("STATUS") == 0 && wsc_rx(type, data, sizeof(data)) >= 0 && !strcmp(type, "ERR"), "unpaired STATUS rejected");
  WCK(wsc_tx("AUTH 123456") == 0 && wsc_rx(type, data, sizeof(data)) == 6 && !strcmp(type, "OK"), "WSC1 pairing");
  WCK(wsc_tx("STATUS") == 0 && wsc_rx(type, data, sizeof(data)) > 0 && strstr(data, "transport=usb-functionfs") && strstr(data, "protocol=WSC1"), "status declares raw USB without IP");
  WCK(wsc_tx("LOG 16000") == 0 && wsc_rx(type, data, sizeof(data)) > 0 && !strcmp(type, "DATA"), "log export over transport");
  WCK(wsc_tx("PING") == 0 && wsc_rx(type, data, sizeof(data)) == 4 && !strcmp(data, "pong"), "request response framing");
  WCK(wsc_tx("UNKNOWN") == 0 && wsc_rx(type, data, sizeof(data)) > 0 && !strcmp(type, "ERR"), "unknown command rejected");
  wsc_stop();
  if (g_wsc_test_peer >= 0) close(g_wsc_test_peer);
  g_wsc_test_peer = -1;
  WCK(wsc_start() == 0, "restart after stop");
  WCK(wsc_tx("PING") == 0 && wsc_rx(type, data, sizeof(data)) > 0 && !strcmp(type, "ERR"), "restart clears authentication");
  wsc_stop();
  if (g_wsc_test_peer >= 0) close(g_wsc_test_peer);
  printf("RESULT %s fails=%d\n", wsc_failures ? "FAIL" : "PASS", wsc_failures);
  return wsc_failures ? 1 : 0;
}
