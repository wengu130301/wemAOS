/* wsc (wemAOS System Connect) P3.14 — raw USB FunctionFS transport.
 * Like ADB in transport shape (USB gadget + bulk endpoint), not in protocol:
 * no TCP/IP, NIC, DHCP, adbd, AUTH version negotiation or adb wire format.
 * Requests remain WSC1 framed text over the USB bulk IN/OUT endpoint.
 * Requires kernel CONFIG_USB_CONFIGFS=y, CONFIG_USB_F_FS=y and CONFIG_USB_CONFIGFS_F_FS=y.
 */
#ifndef P3_NET_WSC_H
#define P3_NET_WSC_H

#define WSC_MAX_LINE 511
/* configfs gadget + separate functionfs mount (instance name must match ffs.wsc) */
#define WSC_FFS "/sys/kernel/config/usb_gadget/wemwsc"
#define WSC_FUNC WSC_FFS "/functions/ffs.wsc"
#define WSC_MOUNT_SRC "wsc"
#define WSC_MOUNT_DIR "/dev/usb-ffs/wsc"
#define WSC_EP0 WSC_MOUNT_DIR "/ep0"
#define WSC_EP1 WSC_MOUNT_DIR "/ep1"   /* bulk OUT (host -> device, we read) */
#define WSC_EP2 WSC_MOUNT_DIR "/ep2"   /* bulk IN  (device -> host, we write) */
#define WSC_USB_VID "0x2a70"
#define WSC_USB_PID "0x5743"

#ifdef WEM_HOST_BUILD
int g_wsc_test_peer = -1; /* test-only socketpair peer, not a phone API */
#endif
static int g_wsc_read_fd = -1;
static int g_wsc_write_fd = -1;
static int g_wsc_ep0_fd = -1;
static int g_wsc_desc_ok;
static int g_wsc_started;
static int g_wsc_bound;
static int g_wsc_authed;
static int g_wsc_connections;
static char g_wsc_line[WSC_MAX_LINE + 1];
static int g_wsc_line_n;
static char g_wsc_token[16];
static char g_wsc_err[192];
static u8 g_wsc_tx[16448];
static int g_wsc_tx_len, g_wsc_tx_off;
static int (*g_wsc_reboot_fn)(int);
static void (*g_wsc_persist_fn)(void);

#ifndef WEM_HOST_BUILD
/* Linux 4.9 FunctionFS epfile read/write is synchronous and waits for the USB
 * transfer even with O_NONBLOCK; only AIO avoids it. To keep the UI loop
 * non-blocking we run ep1/ep2 I/O in two fork() children and talk to them over
 * non-blocking pipes. The UI only ever touches the pipes. */
#ifndef WSC_SYS_fcntl
#define WSC_SYS_fcntl 25
#endif
#define WSC_F_GETFL 3
#define WSC_F_SETFL 4
static int g_wsc_pipe_in = -1;   /* parent reads received bytes from reader child */
static int g_wsc_pipe_out = -1;  /* parent writes response bytes to writer child */
static long g_wsc_pid_rd, g_wsc_pid_wr;
static u64 g_wsc_retry_ms;
/* Handoff values captured at fork for the child function. */
static int g_wsc_ch_ep = -1, g_wsc_ch_in = -1, g_wsc_ch_out = -1;
static int g_wsc_ch_close[6];
static void wsc_workers_stop(void);
static void wsc_try_workers(void);
#endif

#ifdef WEM_HOST_BUILD
static long wsc_raw_read(int fd, void *buf, unsigned long n) { return read(fd, buf, n); }
static long wsc_raw_write(int fd, const void *buf, unsigned long n) { return write(fd, buf, n); }
static void wsc_raw_close(int fd) { if (fd >= 0) close(fd); }
#else
static long wsc_raw_read(int fd, void *buf, unsigned long n) { return sc6(SYS_read, fd, (long)buf, (long)n, 0, 0, 0); }
static long wsc_raw_write(int fd, const void *buf, unsigned long n) { return sc6(SYS_write, fd, (long)buf, (long)n, 0, 0, 0); }
static void wsc_raw_close(int fd) { if (fd >= 0) sc6(SYS_close, fd, 0, 0, 0, 0, 0); }
#endif
static int wsc_would_block(long r) {
#ifdef WEM_HOST_BUILD
  return r < 0 && errno == EAGAIN;
#else
  return r == -11;
#endif
}
static void wsc_copy(char *d, const char *s, int cap) {
  int i = 0;
  if (!d || cap <= 0) return;
  while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}
static void wsc_fail(const char *s) {
  wsc_copy(g_wsc_err, s, (int)sizeof(g_wsc_err));
  dstr("wsc: "); dstr(s); dstr("\n");
}
#ifndef WEM_HOST_BUILD
static void wsc_fail_r(const char *s, long r) {
  char b[192];
  int n = 0;
  while (*s && n < 160) b[n++] = *s++;
  const char *q = " (code ";
  while (*q && n < 185) b[n++] = *q++;
  if (r < 0) { b[n++] = '-'; r = -r; }
  n += sh_utoa(b + n, (u32)r);
  if (n < 190) b[n++] = ')';
  b[n] = 0;
  wsc_fail(b);
}
#endif
static int wsc_write_all(int fd, const void *data, int len) {
  const u8 *p = (const u8 *)data;
  int done = 0;
  while (done < len) {
    long n = wsc_raw_write(fd, p + done, (unsigned long)(len - done));
    if (n == -4) continue; /* EINTR */
    if (n <= 0) return -1; /* includes EAGAIN: poll again later */
    done += (int)n;
  }
  return 0;
}
static int wsc_link_up(void) {
#ifdef WEM_HOST_BUILD
  return g_wsc_read_fd >= 0 && g_wsc_write_fd >= 0;
#else
  return g_wsc_pipe_in >= 0 && g_wsc_pipe_out >= 0 &&
         g_wsc_pid_rd > 0 && g_wsc_pid_wr > 0;
#endif
}
static void wsc_disconnect(void) {
#ifdef WEM_HOST_BUILD
  if (g_wsc_read_fd >= 0) wsc_raw_close(g_wsc_read_fd);
  if (g_wsc_write_fd >= 0 && g_wsc_write_fd != g_wsc_read_fd)
    wsc_raw_close(g_wsc_write_fd);
  g_wsc_read_fd = g_wsc_write_fd = -1;
#else
  wsc_workers_stop();
#endif
  g_wsc_authed = 0;
  g_wsc_line_n = 0;
  g_wsc_tx_len = g_wsc_tx_off = 0;
}
static void wsc_unbind(void) {
#ifndef WEM_HOST_BUILD
  if (g_wsc_bound) {
    /* Empty string unbinds. Do not touch a gadget we did not bind. */
    nd_write_file(WSC_FFS "/UDC", "\n");
    g_wsc_bound = 0;
  }
#endif
}
static void wsc_stop(void) {
  dstr("wsc: stop requested\n");
#ifndef WEM_HOST_BUILD
  if (g_wsc_persist_fn) g_wsc_persist_fn();
#endif
  wsc_disconnect();
#ifndef WEM_HOST_BUILD
  /* Tear down in the order adbd/gadget userspace does: workers dead and their
   * ep1/ep2 fds closed, then close ep0 (resets FunctionFS descriptor state),
   * then unbind UDC.  Unbinding configfs while ep0 was still open crashed the
   * 4.9 FunctionFS gadget and rebooted the phone.  Next start opens ep0 again,
   * re-uploads descriptors because g_wsc_desc_ok was cleared, then rebinds. */
  if (g_wsc_persist_fn) g_wsc_persist_fn();
  if (g_wsc_ep0_fd >= 0) {
    wsc_raw_close(g_wsc_ep0_fd);
    g_wsc_ep0_fd = -1;
  }
  g_wsc_desc_ok = 0;
  wsc_unbind();
#endif
  g_wsc_started = 0;
  dstr("wsc: stopped raw USB transport\n");
}
static int wsc_status_text(char *out, int cap) {
  int n = 0;
  const char *p = "version=P3.14\nservice=wsc\ntransport=usb-functionfs\nprotocol=WSC1\nvid=0x2a70\npid=0x5743\nrunning=";
  while (*p && n < cap - 1) out[n++] = *p++;
  out[n] = 0;
  n += sh_utoa(out + n, g_wsc_started ? 1 : 0);
  p = "\nendpoint=";
  while (*p && n < cap - 1) out[n++] = *p++;
  out[n] = 0;
  n += sh_utoa(out + n, wsc_link_up() ? 1 : 0);
  p = "\nconnected=";
  while (*p && n < cap - 1) out[n++] = *p++;
  out[n] = 0;
  n += sh_utoa(out + n, wsc_link_up() && g_wsc_authed ? 1 : 0);
  p = "\nconnections=";
  while (*p && n < cap - 1) out[n++] = *p++;
  out[n] = 0;
  n += sh_utoa(out + n, g_wsc_connections);
  p = "\nerror=";
  while (*p && n < cap - 1) out[n++] = *p++;
  out[n] = 0;
  wsc_copy(out + n, g_wsc_err, cap - n);
  return sh_len(out);
}
static int wsc_response(const char *type, const void *data, int len) {
  char h[64];
  int n = 0;
  const char *p = "WSC1 ";
  if (!wsc_link_up()) return -1;
  while (*p) h[n++] = *p++;
  p = type;
  while (*p) h[n++] = *p++;
  h[n++] = ' ';
  n += sh_utoa(h + n, (u32)len);
  h[n++] = '\n';
  /* Queue rather than blocking the UI or dropping a response on EAGAIN. */
  if (g_wsc_tx_off < g_wsc_tx_len) return -1;
  if (n + len > (int)sizeof(g_wsc_tx)) return -1;
  for (int i = 0; i < n; i++) g_wsc_tx[g_wsc_tx_len++] = (u8)h[i];
  for (int i = 0; i < len; i++) g_wsc_tx[g_wsc_tx_len++] = ((const u8 *)data)[i];
  return 0;
}
static void wsc_flush_tx(void) {
#ifdef WEM_HOST_BUILD
  /* socketpair test fixture is non-blocking for both directions. */
  int budget = 32;
  while (budget-- > 0 && g_wsc_tx_off < g_wsc_tx_len && g_wsc_write_fd >= 0) {
    int left = g_wsc_tx_len - g_wsc_tx_off;
    int part = left > 512 ? 512 : left;
    long r = wsc_raw_write(g_wsc_write_fd, g_wsc_tx + g_wsc_tx_off, (unsigned long)part);
    if (r == -4) continue;
    if (r <= 0) return;
    g_wsc_tx_off += (int)r;
  }
#else
  /* Feed the writer child through its non-blocking pipe. The child alone
   * blocks on the USB IN endpoint; the UI loop must never write to ep2. */
  int budget = 8;
  while (budget-- > 0 && g_wsc_tx_off < g_wsc_tx_len && g_wsc_pipe_out >= 0) {
    int left = g_wsc_tx_len - g_wsc_tx_off;
    int part = left > 4096 ? 4096 : left;
    long r = wsc_raw_write(g_wsc_pipe_out, g_wsc_tx + g_wsc_tx_off, (unsigned long)part);
    if (r == -4) continue;
    if (r == -11) return; /* pipe full: retry next frame */
    if (r <= 0) return;   /* writer gone (EPIPE); respawn path resets tx */
    g_wsc_tx_off += (int)r;
  }
#endif
  if (g_wsc_tx_off == g_wsc_tx_len) g_wsc_tx_len = g_wsc_tx_off = 0;
}
static void wsc_command(char *cmd) {
  char text[320];
  if (!g_wsc_authed) {
    if (sh_starts(cmd, "AUTH ") && sh_streq(cmd + 5, g_wsc_token)) {
      g_wsc_authed = 1;
      g_wsc_err[0] = 0;
      wsc_response("OK", "paired", 6);
      dstr("wsc: paired over USB\n");
    } else {
      wsc_response("ERR", "pairing required", 15);
    }
    return;
  }
  if (sh_streq(cmd, "STATUS")) {
    int n = wsc_status_text(text, (int)sizeof(text));
    wsc_response("DATA", text, n);
  } else if (sh_starts(cmd, "LOG ")) {
    int want = 0;
    { const char *q = cmd + 4; while (*q >= '0' && *q <= '9') want = want * 10 + (*q++ - '0'); }
    if (want < 256) want = 256;
    if (want > 16000) want = 16000;
    u32 total = dbg_len;
    u32 start = total > (u32)want ? total - (u32)want : 0;
    while (start > 0 && ((u8)dbg[start] & 0xC0) == 0x80) start--;
    wsc_response("DATA", dbg + start, (int)(total - start));
  } else if (sh_streq(cmd, "FLUSH")) {
    if (g_wsc_persist_fn) g_wsc_persist_fn();
    wsc_response("OK", "flushed", 7);
  } else if (sh_streq(cmd, "PSTORE")) {
    static char pbuf[16000];
    int pn = hw_pstore_read(pbuf, (int)sizeof(pbuf));
    if (pn <= 0) wsc_response("DATA", "(no pstore crash record)", 24);
    else wsc_response("DATA", pbuf, pn);
  } else if (sh_streq(cmd, "PING")) {
    wsc_response("OK", "pong", 4);
  } else if (sh_streq(cmd, "REBOOT") || sh_streq(cmd, "RECOVERY")) {
    int recovery = cmd[0] == 'R' && cmd[1] == 'E' && cmd[2] == 'C';
    wsc_response("OK", recovery ? "recovery" : "reboot", recovery ? 8 : 6);
    if (g_wsc_reboot_fn) g_wsc_reboot_fn(recovery);
  } else {
    wsc_response("ERR", "unknown command", 15);
  }
}

/* Linux FunctionFS ABI (include/uapi/linux/usb/functionfs.h + ch9.h + ffs-test):
 *   16-byte legacy descs head { magic=1, length, fs_count, hs_count }
 *   fs_count/hs_count are NUMBERS OF DESCRIPTORS (not bytes).
 *   The blob holds interface(9) + 2 endpoints(7+7) ONLY: a config descriptor
 *   must NOT be supplied, the composite layer generates config itself and
 *   ffs_do_single_desc() rejects USB_DT_CONFIG with -EINVAL.
 * Strings head { magic=2, length, str_count, lang_count } + lang(le16)
 *   + str_count NUL-terminated ASCII/UTF-8 byte strings (kernel turns them
 *   into UTF-16LE USB string descriptors; no length prefix, no UTF-16 here). */
struct __attribute__((packed)) wsc_ep_desc {
  u8 bLength, bDescriptorType, bEndpointAddress, bmAttributes;
  u16 wMaxPacketSize;
  u8 bInterval;
};
struct __attribute__((packed)) wsc_intf_desc {
  u8 bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting;
  u8 bNumEndpoints, bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface;
};
struct __attribute__((packed)) wsc_speed_descs {
  struct wsc_intf_desc intf;
  struct wsc_ep_desc out_ep; /* ep1: host -> phone */
  struct wsc_ep_desc in_ep;  /* ep2: phone -> host */
};
struct __attribute__((packed)) wsc_descs_blob {
  u32 magic, length, fs_count, hs_count;
  struct wsc_speed_descs fs, hs;
};
struct __attribute__((packed)) wsc_strings_blob {
  u32 magic, length, str_count, lang_count;
  u16 lang;
  char name[11]; /* "wemAOS WSC" + NUL */
};
typedef char wsc_descs_size_check[(sizeof(struct wsc_descs_blob) == 62) ? 1 : -1];
typedef char wsc_strings_size_check[(sizeof(struct wsc_strings_blob) == 29) ? 1 : -1];
static void wsc_fill_speed(struct wsc_speed_descs *s, u16 maxp) {
  u8 *p = (u8 *)s;
  for (u32 i = 0; i < sizeof(*s); i++) p[i] = 0;
  s->intf.bLength = 9; s->intf.bDescriptorType = 4;
  s->intf.bInterfaceNumber = 0; s->intf.bAlternateSetting = 0;
  s->intf.bNumEndpoints = 2; s->intf.bInterfaceClass = 0xff;
  s->intf.bInterfaceSubClass = 0x01; s->intf.bInterfaceProtocol = 0x01;
  s->intf.iInterface = 1;
  s->out_ep.bLength = 7; s->out_ep.bDescriptorType = 5;
  s->out_ep.bEndpointAddress = 0x01; /* EP1 OUT: host -> phone */
  s->out_ep.bmAttributes = 2; s->out_ep.wMaxPacketSize = maxp; s->out_ep.bInterval = 0;
  s->in_ep.bLength = 7; s->in_ep.bDescriptorType = 5;
  s->in_ep.bEndpointAddress = 0x82;  /* EP2 IN: phone -> host */
  s->in_ep.bmAttributes = 2; s->in_ep.wMaxPacketSize = maxp; s->in_ep.bInterval = 0;
}
static void wsc_fill_descs(struct wsc_descs_blob *d) {
  u8 *p = (u8 *)d;
  for (u32 i = 0; i < sizeof(*d); i++) p[i] = 0;
  d->magic = 1; d->length = (u32)sizeof(*d);
  d->fs_count = 3; d->hs_count = 3;
  wsc_fill_speed(&d->fs, 64);
  wsc_fill_speed(&d->hs, 512);
}
static void wsc_fill_strings(struct wsc_strings_blob *s) {
  u8 *p = (u8 *)s;
  for (u32 i = 0; i < sizeof(*s); i++) p[i] = 0;
  s->magic = 2; s->length = (u32)sizeof(*s);
  s->str_count = 1; s->lang_count = 1; s->lang = 0x0409;
  const char *t = "wemAOS WSC";
  for (int i = 0; i < 10; i++) s->name[i] = t[i];
  s->name[10] = 0;
}
#ifndef WEM_HOST_BUILD
static long wsc_ep0_write(int fd, const void *buf, long len) {
  for (;;) {
    long r = wsc_raw_write(fd, buf, (unsigned long)len);
    if (r == -4) continue; /* EINTR */
    return r;
  }
}
static void wsc_fd_nonblock(int fd) {
  long fl = sc6(WSC_SYS_fcntl, fd, WSC_F_GETFL, 0, 0, 0, 0);
  if (fl >= 0) sc6(WSC_SYS_fcntl, fd, WSC_F_SETFL, fl | O_NONBLOCK, 0, 0, 0);
}
static void wsc_child_close_unused(void) {
  for (int i = 0; i < 6; i++) {
    if (g_wsc_ch_close[i] >= 0) {
      wsc_raw_close(g_wsc_ch_close[i]);
      g_wsc_ch_close[i] = -1;
    }
  }
}
/* Child: blocking read(ep1) -> pipe to parent. Killing it closes ep1. */
static void wsc_reader_child(void) {
  int ep = g_wsc_ch_ep, out = g_wsc_ch_out;
  wsc_child_close_unused();
  u8 b[512];
  for (;;) {
    long n = wsc_raw_read(ep, b, (unsigned long)sizeof(b));
    if (n == -4) continue;
    if (n <= 0) break;
    int off = 0;
    while (off < n) {
      long w = wsc_raw_write(out, b + off, (unsigned long)(n - off));
      if (w == -4) continue;
      if (w <= 0) return;
      off += (int)w;
    }
  }
}
/* Child: pipe from parent -> blocking write(ep2). */
static void wsc_writer_child(void) {
  int in = g_wsc_ch_in, ep = g_wsc_ch_ep;
  wsc_child_close_unused();
  u8 b[512];
  for (;;) {
    long n = wsc_raw_read(in, b, (unsigned long)sizeof(b));
    if (n == -4) continue;
    if (n <= 0) break;
    int off = 0;
    while (off < n) {
      long w = wsc_raw_write(ep, b + off, (unsigned long)(n - off));
      if (w == -4) continue;
      if (w <= 0) return;
      off += (int)w;
    }
  }
}
static void wsc_workers_stop(void) {
  if (g_wsc_pipe_out >= 0) { wsc_raw_close(g_wsc_pipe_out); g_wsc_pipe_out = -1; }
  if (g_wsc_pipe_in >= 0) { wsc_raw_close(g_wsc_pipe_in); g_wsc_pipe_in = -1; }
  if (g_wsc_pid_wr > 0) proc_kill(g_wsc_pid_wr);
  if (g_wsc_pid_rd > 0) proc_kill(g_wsc_pid_rd);
  int st = 0;
  for (int k = 0; k < 500 && (g_wsc_pid_rd > 0 || g_wsc_pid_wr > 0); k++) {
    if (g_wsc_pid_rd > 0 && proc_reap(g_wsc_pid_rd, &st)) g_wsc_pid_rd = 0;
    if (g_wsc_pid_wr > 0 && proc_reap(g_wsc_pid_wr, &st)) g_wsc_pid_wr = 0;
    if (g_wsc_pid_rd > 0 || g_wsc_pid_wr > 0) sleep_ms(2);
  }
  if (g_wsc_pid_rd > 0 || g_wsc_pid_wr > 0)
    dstr("wsc: worker reaped timeout\n");
}
static int wsc_workers_start(void) {
  if (wsc_link_up()) return 0;
  int st = 0;
  if (g_wsc_pid_rd > 0 && proc_reap(g_wsc_pid_rd, &st)) g_wsc_pid_rd = 0;
  if (g_wsc_pid_wr > 0 && proc_reap(g_wsc_pid_wr, &st)) g_wsc_pid_wr = 0;
  if (g_wsc_pid_rd > 0 || g_wsc_pid_wr > 0) return -1;
  if (g_wsc_pipe_in >= 0) { wsc_raw_close(g_wsc_pipe_in); g_wsc_pipe_in = -1; }
  if (g_wsc_pipe_out >= 0) { wsc_raw_close(g_wsc_pipe_out); g_wsc_pipe_out = -1; }
  if (!nd_path_exists(WSC_EP1) || !nd_path_exists(WSC_EP2)) return -1;
  /* Open WITHOUT O_NONBLOCK: FunctionFS only uses O_NONBLOCK before the
   * endpoint is enabled; after that read/write block for the USB transfer.
   * These fds are never read/written by the parent, only by the children. */
  int ep_out = (int)sc6(SYS_openat, AT_FDCWD, (long)WSC_EP1, O_RDWR | O_CLOEXEC, 0, 0, 0);
  int ep_in  = (int)sc6(SYS_openat, AT_FDCWD, (long)WSC_EP2, O_RDWR | O_CLOEXEC, 0, 0, 0);
  if (ep_out < 0 || ep_in < 0) {
    if (ep_out >= 0) wsc_raw_close(ep_out);
    if (ep_in >= 0) wsc_raw_close(ep_in);
    return -1;
  }
  int pin[2] = {-1, -1}, pout[2] = {-1, -1};
  if (sc6(SYS_pipe2, (long)pin, O_CLOEXEC, 0, 0, 0, 0) != 0) {
    wsc_raw_close(ep_out); wsc_raw_close(ep_in);
    return -1;
  }
  if (sc6(SYS_pipe2, (long)pout, O_CLOEXEC, 0, 0, 0, 0) != 0) {
    wsc_raw_close(ep_out); wsc_raw_close(ep_in);
    wsc_raw_close(pin[0]); wsc_raw_close(pin[1]);
    return -1;
  }
  wsc_fd_nonblock(pin[0]);
  wsc_fd_nonblock(pout[1]);

  /* reader: owns ep_out (ep1) and pin[1] */
  g_wsc_ch_ep = ep_out; g_wsc_ch_out = pin[1]; g_wsc_ch_in = -1;
  g_wsc_ch_close[0] = ep_in;
  g_wsc_ch_close[1] = pout[0];
  g_wsc_ch_close[2] = pout[1];
  g_wsc_ch_close[3] = pin[0];
  g_wsc_ch_close[4] = g_wsc_ep0_fd;
  g_wsc_ch_close[5] = -1;
  long pr = proc_spawn(wsc_reader_child);
  if (pr <= 0) {
    wsc_raw_close(ep_out); wsc_raw_close(ep_in);
    wsc_raw_close(pin[0]); wsc_raw_close(pin[1]);
    wsc_raw_close(pout[0]); wsc_raw_close(pout[1]);
    return -1;
  }
  /* writer: owns ep_in (ep2) and pout[0] */
  g_wsc_ch_ep = ep_in; g_wsc_ch_in = pout[0]; g_wsc_ch_out = -1;
  g_wsc_ch_close[0] = ep_out;
  g_wsc_ch_close[1] = pin[0];
  g_wsc_ch_close[2] = pin[1];
  g_wsc_ch_close[3] = pout[1];
  g_wsc_ch_close[4] = g_wsc_ep0_fd;
  g_wsc_ch_close[5] = -1;
  long pw = proc_spawn(wsc_writer_child);
  if (pw <= 0) {
    proc_kill(pr);
    for (int k = 0; k < 40 && !proc_reap(pr, &st); k++) sleep_ms(2);
    wsc_raw_close(ep_out); wsc_raw_close(ep_in);
    wsc_raw_close(pin[0]); wsc_raw_close(pin[1]);
    wsc_raw_close(pout[0]); wsc_raw_close(pout[1]);
    return -1;
  }
  /* parent keeps pin[0] (read) and pout[1] (write) only */
  wsc_raw_close(ep_out); wsc_raw_close(ep_in);
  wsc_raw_close(pin[1]); wsc_raw_close(pout[0]);
  g_wsc_pipe_in = pin[0];
  g_wsc_pipe_out = pout[1];
  g_wsc_pid_rd = pr;
  g_wsc_pid_wr = pw;
  g_wsc_retry_ms = hw_mono_ms() + 250;
  return 0;
}
/* Linux 4.9 f_fs.c: once ep0 upload fails, ffs->state becomes FFS_CLOSING and
 * ep0 open returns -EBUSY forever while the instance stays mounted. A later
 * start would see EBUSY on mount and "挂载失败", masking the original error.
 * Setup therefore detaches+remounts the stale mount once and opens ep0 as the
 * readiness check (kept open, never open/close probed: closing the last fd
 * resets descriptors and desc_ready). */
static long wsc_umount2_retry(void) {
  /* arm64 __NR_umount2 = 39, MNT_DETACH = 2 */
  return sc6(39, (long)WSC_MOUNT_DIR, 2, 0, 0, 0, 0);
}
static int wsc_open_ep0(void) {
  return (int)sc6(SYS_openat, AT_FDCWD, (long)WSC_EP0, O_RDWR | O_CLOEXEC, 0, 0, 0);
}
static long wsc_mount_ffs(void) {
  long r = sc6(ND_SYS_mount, (long)WSC_MOUNT_SRC, (long)WSC_MOUNT_DIR,
               (long)"functionfs", 0, 0, 0);
  dstr("wsc: functionfs mount r="); dnum(r); dstr("\n");
  if (r == 0) return 0;
  /* If the kernel names the function instance by the full configfs name,
   * try that too. Harmless on 4.9 where the name is the suffix after "ffs.". */
  if (r == -2) {
    long r2 = sc6(ND_SYS_mount, (long)"ffs.wsc", (long)WSC_MOUNT_DIR,
                  (long)"functionfs", 0, 0, 0);
    dstr("wsc: functionfs mount ffs.wsc r="); dnum(r2); dstr("\n");
    if (r2 == 0) return 0;
  }
  return r;
}
static int wsc_ffs_setup(void) {
  /* 互斥第一道闸：USB 联网（wem0 NCM）还占着 UDC 时，绝不能建 gadget / 挂
   * functionfs / 写描述符。真机事故：先开 USB 联网再点「启动 wsc」，旧逻辑会一路
   * 做到写 UDC 才被内核 -EBUSY 拒绝，然后 wsc_stop() 在半成品状态关 ep0，
   * 4.9 FunctionFS + 正在跑的 NCM 直接 panic 重启。这里什么都不碰就返回。 */
  if (nd_udc_taken_by_other("wemwsc")) {
    wsc_fail("UDC 已被 USB 联网占用，请先点「关闭 USB 联网」再启动 wsc");
    return -1;
  }
  nd_mkdir("/dev/usb-ffs");
  nd_mkdir(WSC_MOUNT_DIR);
  nd_mkdir("/sys/kernel/config");
  long cfm = sc6(ND_SYS_mount, (long)"configfs", (long)"/sys/kernel/config", (long)"configfs", 0, 0, 0);
  dstr("wsc: configfs mount r="); dnum(cfm); dstr("\n");
  /* 先把角色切到外设，再等 UDC 注册（dual_role 切角色是异步的） */
  nd_force_device_role();
  int udc_ok = 0;
  for (int t = 0; t < 10; t++) {
    if (nd_udc_ready()) { udc_ok = 1; break; }
    if (t == 4) nd_force_device_role();
    sleep_ms(50);
  }
  if (!udc_ok) {
    nd_dump_udc_diag();
    if (!nd_path_exists("/sys/class/udc"))
      wsc_fail("未发现 UDC 控制器：/sys/class/udc 不存在");
    else
      wsc_fail("未发现 UDC 控制器：/sys/class/udc 为空（dwc3 未注册）");
    return -1;
  }
  if (nd_mkdir(WSC_FFS) != 0 || nd_mkdir(WSC_FFS "/functions") != 0 ||
      nd_mkdir(WSC_FFS "/configs") != 0 || nd_mkdir(WSC_FFS "/configs/c.1") != 0 ||
      nd_mkdir(WSC_FFS "/configs/c.1/strings") != 0 ||
      nd_mkdir(WSC_FFS "/configs/c.1/strings/0x409") != 0 ||
      nd_mkdir(WSC_FFS "/strings") != 0 || nd_mkdir(WSC_FFS "/strings/0x409") != 0 ||
      nd_mkdir(WSC_FUNC) != 0) {
    dstr("wsc: gadget dir create failed (configfs mount r="); dnum(cfm); dstr(")\n");
    wsc_fail("创建 FunctionFS gadget 目录失败（configfs 不可用）");
    return -1;
  }
  if (nd_write_file(WSC_FFS "/idVendor", WSC_USB_VID) != 0 ||
      nd_write_file(WSC_FFS "/idProduct", WSC_USB_PID) != 0 ||
      nd_write_file(WSC_FFS "/bcdDevice", "0x0100") != 0 ||
      nd_write_file(WSC_FFS "/bcdUSB", "0x0200") != 0 ||
      nd_write_file(WSC_FFS "/strings/0x409/serialnumber", "wemAOS0001") != 0 ||
      nd_write_file(WSC_FFS "/strings/0x409/manufacturer", "wemAOS") != 0 ||
      nd_write_file(WSC_FFS "/strings/0x409/product", "wemAOS WSC") != 0 ||
      nd_write_file(WSC_FFS "/configs/c.1/strings/0x409/configuration", "wemAOS Debug") != 0) {
    wsc_fail("设置 USB 标识失败");
    return -1;
  }
  if (!nd_path_exists(WSC_FFS "/configs/c.1/ffs.wsc")) {
    if (sc6(ND_SYS_symlinkat, (long)WSC_FUNC, AT_FDCWD,
            (long)WSC_FFS "/configs/c.1/ffs.wsc", 0, 0, 0) != 0) {
      wsc_fail("链接 FunctionFS 到配置失败");
      return -1;
    }
  }
  /* 挂载或打开失败时用 (code N) 把真实 errno 交给界面和实时诊断 */
  if (g_wsc_ep0_fd < 0) {
    g_wsc_ep0_fd = wsc_open_ep0();
    if (g_wsc_ep0_fd < 0) {
      int open_err = g_wsc_ep0_fd;
      if (!nd_path_exists(WSC_MOUNT_DIR)) {
        wsc_fail("挂载点 /dev/usb-ffs/wsc 不存在（创建目录失败）");
        return -1;
      }
      long mr = wsc_mount_ffs();
      g_wsc_ep0_fd = wsc_open_ep0();
      if (g_wsc_ep0_fd < 0) {
        /* Stale mount from a failed attempt or a kernel-closed instance:
         * detach it and mount fresh once. */
        long ur = wsc_umount2_retry();
        dstr("wsc: stale mount detach r="); dnum(ur); dstr("\n");
        sleep_ms(30);
        if (ur == 0) {
          long mr2 = wsc_mount_ffs();
          if (mr2 != 0) mr = mr2;
          g_wsc_ep0_fd = wsc_open_ep0();
        }
      }
      if (g_wsc_ep0_fd < 0) {
        long code = mr != 0 ? mr : open_err;
        dstr("wsc: ep0 open r="); dnum(g_wsc_ep0_fd); dstr(" mount r="); dnum(mr); dstr("\n");
        if (mr == -2 || mr == -19)
          wsc_fail_r("挂载 FunctionFS 失败：内核无 functionfs 实例（实例名或挂载点不匹配）", mr);
        else if (mr == -16)
          wsc_fail_r("挂载 FunctionFS 失败：实例被占用（先停止 USB 联网并重试）", mr);
        else if (mr != 0)
          wsc_fail_r("挂载 FunctionFS 失败", mr);
        else
          wsc_fail_r("挂载 FunctionFS 成功但打开 ep0 失败", code);
        return -1;
      }
    }
  }
  /* 描述符+字符串只需且只能写一次；ep0 保持打开，避免实例被重置 */
  if (!g_wsc_desc_ok) {
    if (g_wsc_ep0_fd < 0) {
      g_wsc_ep0_fd = (int)sc6(SYS_openat, AT_FDCWD, (long)WSC_EP0,
          O_RDWR | O_CLOEXEC, 0, 0, 0);
      if (g_wsc_ep0_fd < 0) { wsc_fail("打开 FunctionFS ep0 失败"); return -1; }
    }
    struct wsc_descs_blob d;
    struct wsc_strings_blob s;
    wsc_fill_descs(&d);
    wsc_fill_strings(&s);
    long w1 = wsc_ep0_write(g_wsc_ep0_fd, &d, (long)sizeof(d));
    if (w1 != (long)sizeof(d)) {
      dstr("wsc: write descs r="); dnum(w1); dstr(" size="); dnum((long)sizeof(d)); dstr("\n");
      wsc_raw_close(g_wsc_ep0_fd); g_wsc_ep0_fd = -1; g_wsc_desc_ok = 0;
      wsc_fail_r("写入 USB 描述符失败", w1);
      return -1;
    }
    long w2 = wsc_ep0_write(g_wsc_ep0_fd, &s, (long)sizeof(s));
    if (w2 != (long)sizeof(s)) {
      dstr("wsc: write strings r="); dnum(w2); dstr(" size="); dnum((long)sizeof(s)); dstr("\n");
      wsc_raw_close(g_wsc_ep0_fd); g_wsc_ep0_fd = -1; g_wsc_desc_ok = 0;
      wsc_fail_r("写入 USB 字符串描述符失败", w2);
      return -1;
    }
    g_wsc_desc_ok = 1;
    dstr("wsc: FunctionFS descriptors accepted\n");
  }
  for (int t = 0; t < 10 && (!nd_path_exists(WSC_EP1) || !nd_path_exists(WSC_EP2)); t++)
    sleep_ms(20);
  if (!nd_path_exists(WSC_EP1) || !nd_path_exists(WSC_EP2)) {
    wsc_fail("FunctionFS 未生成 ep1/ep2 端点文件");
    return -1;
  }
  char udc[64], bound[64];
  bound[0] = 0;
  if (nd_read_file(WSC_FFS "/UDC", bound, sizeof(bound)) >= 0) {
    for (int i = 0; bound[i]; i++) if (bound[i] == '\n' || bound[i] == '\r' || bound[i] == ' ') bound[i] = 0;
  }
  if (!bound[0]) {
    if (!nd_udc_pick(udc, sizeof(udc))) { wsc_fail("没有可绑定的 UDC"); return -1; }
    dstr("wsc: bind UDC "); dstr(udc); dstr("\n");
    int br = nd_write_file(WSC_FFS "/UDC", udc);
    if (br != 0) {
      dstr("wsc: write UDC r="); dnum(br); dstr("\n");
      nd_dump_udc_diag();
      if (br == -16) wsc_fail("UDC 已被其他 gadget 占用（请先停止 USB 联网）");
      else wsc_fail("UDC 绑定失败（USB 控制器/角色，与网卡无关）");
      return -1;
    }
  } else {
    dstr("wsc: gadget already bound to "); dstr(bound); dstr("\n");
  }
  g_wsc_bound = 1;
  if (wsc_workers_start() != 0) {
    wsc_fail("UDC 已绑定，等待 USB 端点就绪；请保持连接并再次启动 wsc");
    return 1; /* bound: keep gadget alive and retry workers later */
  }
  return 0;
}
static void wsc_try_workers(void) {
  if (!g_wsc_started) return;
  if (wsc_link_up()) return;
  int st = 0;
  if (g_wsc_pid_rd > 0 && proc_reap(g_wsc_pid_rd, &st)) g_wsc_pid_rd = 0;
  if (g_wsc_pid_wr > 0 && proc_reap(g_wsc_pid_wr, &st)) g_wsc_pid_wr = 0;
  if (g_wsc_pid_rd > 0 || g_wsc_pid_wr > 0) {
    /* One side died (USB reset/unplug): stop the other, reset protocol. */
    wsc_workers_stop();
    g_wsc_authed = 0; g_wsc_line_n = 0; g_wsc_tx_len = g_wsc_tx_off = 0;
    g_wsc_retry_ms = hw_mono_ms() + 250;
    return;
  }
  if (g_wsc_pipe_in >= 0 || g_wsc_pipe_out >= 0) {
    if (g_wsc_pipe_in >= 0) { wsc_raw_close(g_wsc_pipe_in); g_wsc_pipe_in = -1; }
    if (g_wsc_pipe_out >= 0) { wsc_raw_close(g_wsc_pipe_out); g_wsc_pipe_out = -1; }
    g_wsc_authed = 0; g_wsc_line_n = 0; g_wsc_tx_len = g_wsc_tx_off = 0;
  }
  u64 now = hw_mono_ms();
  if (now < g_wsc_retry_ms) return;
  g_wsc_retry_ms = now + 250;
  if (wsc_workers_start() == 0) {
    g_wsc_err[0] = 0;
    dstr("wsc: raw USB workers started (ep1 OUT / ep2 IN)\n");
  }
}
#endif

static int wsc_start(void) {
#ifndef WEM_HOST_BUILD
  if (g_wsc_started) {
    wsc_try_workers();
    return wsc_link_up() ? 0 : -1;
  }
#endif
  g_wsc_err[0] = 0;
#ifdef WEM_HOST_BUILD
  /* Host simulation transport: socketpair is ONLY a test fixture, never shipped
   * as a fallback on the phone. wsc_test_connect() supplies the peer. */
  int sv[2];
#ifdef _WIN32
  wsc_fail("当前主机模拟器不支持 socketpair"); return -1;
#else
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { wsc_fail("模拟 USB 通道创建失败"); return -1; }
  fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL, 0) | O_NONBLOCK);
  fcntl(sv[1], F_SETFL, fcntl(sv[1], F_GETFL, 0) | O_NONBLOCK);
  g_wsc_read_fd = g_wsc_write_fd = sv[0];
  g_wsc_test_peer = sv[1];
#endif
#else
  /* 已经在跑就直接补 workers，不要重复建 gadget。 */
  if (nd_udc_taken_by_other("wemwsc")) {
    /* 拒绝时不能走 wsc_stop()：此时本进程没有可拆的东西，乱拆 ep0/UDC 反而危险。 */
    wsc_fail("UDC 已被 USB 联网占用，请先点「关闭 USB 联网」再启动 wsc");
    return -1;
  }
  int setup = wsc_ffs_setup();
  if (setup < 0) {
    wsc_stop();
    return -1;
  }
#endif
  g_wsc_started = 1;
  g_wsc_line_n = 0;
#ifndef WEM_HOST_BUILD
  if (setup == 1) return -1;
#endif
  dstr("wsc: raw USB endpoint ready (no NIC/IP/TCP)\n");
  return 0;
}
static void wsc_poll(void) {
#ifdef WEM_HOST_BUILD
  if (!g_wsc_started || g_wsc_read_fd < 0) return;
  wsc_flush_tx();
  u8 b[256];
  int budget = 1024;
  while (budget-- > 0) {
    long n = wsc_raw_read(g_wsc_read_fd, b, 1);
    if (wsc_would_block(n)) return;
    if (n == -4) continue; /* EINTR */
    if (n <= 0) { wsc_disconnect(); return; }
    if (b[0] == '\n') {
      g_wsc_line[g_wsc_line_n] = 0;
      wsc_command(g_wsc_line);
      g_wsc_line_n = 0;
    } else if (b[0] != '\r') {
      if (g_wsc_line_n < WSC_MAX_LINE) g_wsc_line[g_wsc_line_n++] = (char)b[0];
      else { wsc_disconnect(); return; }
    }
  }
#else
  wsc_try_workers();
  if (!g_wsc_started || !wsc_link_up()) return;
  wsc_flush_tx();
  u8 b[512];
  int budget = 4096;
  while (budget > 0) {
    long n = wsc_raw_read(g_wsc_pipe_in, b, (unsigned long)sizeof(b));
    if (n == -11) break;        /* EAGAIN: no more command bytes this frame */
    if (n == -4) continue;      /* EINTR */
    if (n <= 0) { wsc_disconnect(); return; } /* reader closed / died */
    budget -= (int)n;
    for (int i = 0; i < (int)n; i++) {
      char c = (char)b[i];
      if (c == '\n') {
        g_wsc_line[g_wsc_line_n] = 0;
        wsc_command(g_wsc_line);
        g_wsc_line_n = 0;
      } else if (c != '\r') {
        if (g_wsc_line_n < WSC_MAX_LINE) g_wsc_line[g_wsc_line_n++] = c;
        else { wsc_disconnect(); return; }
      }
    }
  }
  if (wsc_link_up()) wsc_flush_tx();
#endif
}
#endif
