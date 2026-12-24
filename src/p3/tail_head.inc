/* ==================================================================
 * wemAOS P2.0 设备运行时尾段：
 *   DRM 双缓冲 / 输入子进程 复用 P1.1；
 *   渲染与交互交给 Wemthon 虚拟机里的内嵌 .wpy 应用。
 * ================================================================== */
typedef signed int s32;

/* ================================================================== P1.0
 * 常驻图形底座：
 *   - 双 dumb buffer + DRM page flip（vblank 节拍，无撕裂）
 *   - 输入子进程（clone + pipe）：触摸 / 按键 → 显示进程
 *   - 动画层：釉滴呼吸光晕 / 指尖暖光 / 点按涟漪
 * ================================================================== */
#define DRM_MODE_PAGE_FLIP_EVENT 0x01
struct drm_mode_crtc_page_flip {
  u32 crtc_id;
  u32 fb_id;
  u32 flags;
  u32 reserved;
  u64 user_data;
};
#define DRM_IOCTL_MODE_PAGE_FLIP WEM_IOC(3, 'd', 0xB0, sizeof(struct drm_mode_crtc_page_flip))

static long g_drm_fd = -1;
static u32 g_crtc_id, g_w, g_h, g_pitch_px;
static u32 g_fb_id[2];
static u32 *g_fb_mem[2];
static u32 g_chosen_conn;
static struct drm_mode_modeinfo g_mode;

static long drm_setcrtc(int buf) {
  struct drm_mode_crtc crtc;
  memset(&crtc, 0, sizeof(crtc));
  crtc.crtc_id = g_crtc_id;
  crtc.fb_id = g_fb_id[buf];
  crtc.set_connectors_ptr = (u64)&g_chosen_conn;
  crtc.count_connectors = 1;
  crtc.mode = g_mode;
  crtc.mode_valid = 1;
  return x_ioctl(g_drm_fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
}

static u64 time_ms(void) {
  struct timespec64 ts;
  ts.sec = 0;
  ts.nsec = 0;
  sc6(SYS_clock_gettime, 1, (long)&ts, 0, 0, 0, 0);
  return (u64)ts.sec * 1000ULL + (u64)(ts.nsec / 1000000L);
}

static int drm_setup(const char **why) {
  long fd = -1;
  int tries = 0;
  for (int i = 0; i < 150 && fd < 0; i++) {
    fd = x_open("/dev/dri/card0", O_RDWR | O_NONBLOCK);
    tries = i + 1;
    if (fd < 0) sleep_ms(100);
  }
  dstr("open /dev/dri/card0 tries="); dnum(tries); dstr(" fd="); dnum(fd); dstr("\n");
  if (fd < 0) { *why = "no /dev/dri/card0 after 15s"; return -1; }
  g_drm_fd = fd;

  long r = x_ioctl(fd, DRM_IOCTL_SET_MASTER, 0);
  dkv("SET_MASTER", r);

  struct drm_mode_card_res res;
  memset(&res, 0, sizeof(res));
  r = x_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
  dstr("GETRESOURCES1 r="); dnum(r);
  dstr(" nc="); dnum(res.count_connectors);
  dstr(" ne="); dnum(res.count_encoders);
  dstr(" nr="); dnum(res.count_crtcs);
  dstr(" nfb="); dnum(res.count_fbs);
  dstr(" w="); dnum(res.min_width); dstr("-"); dnum(res.max_width);
  dstr(" h="); dnum(res.min_height); dstr("-"); dnum(res.max_height);
  dstr("\n");
  if (r < 0) { *why = "GETRESOURCES fail"; return -2; }
  u32 nc = res.count_connectors, ne = res.count_encoders, nr = res.count_crtcs;
  if (nc > 32) nc = 32;
  if (ne > 32) ne = 32;
  if (nr > 32) nr = 32;
  memset(&res, 0, sizeof(res));
  res.count_connectors = nc;
  res.count_encoders = ne;
  res.count_crtcs = nr;
  res.connector_id_ptr = (u64)g_conn_ids;
  res.encoder_id_ptr = (u64)g_enc_ids;
  res.crtc_id_ptr = (u64)g_crtc_ids;
  r = x_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
  dstr("GETRESOURCES2 r="); dnum(r);
  dstr(" crtcs="); for (u32 i = 0; i < nr; i++) { dnum((long)g_crtc_ids[i]); dstr(","); }
  dstr(" encs="); for (u32 i = 0; i < ne; i++) { dnum((long)g_enc_ids[i]); dstr(","); }
  dstr(" conns="); for (u32 i = 0; i < nc; i++) { dnum((long)g_conn_ids[i]); dstr(","); }
  dstr("\n");
  if (r < 0) { *why = "GETRESOURCES(ids) fail"; return -3; }

  /* connector / mode（4.9 UAPI 字段顺序已在结构体里对齐） */
  int chosen = -1;
  struct drm_mode_modeinfo mode;
  memset(&mode, 0, sizeof(mode));
  u32 chosen_conn = 0, chosen_enc = 0;
  for (u32 i = 0; i < nc; i++) {
    struct drm_mode_get_connector c;
    memset(&c, 0, sizeof(c));
    c.connector_id = g_conn_ids[i];
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
    dstr("conn["); dnum((long)i); dstr("] id="); dnum((long)g_conn_ids[i]);
    dstr(" r1="); dnum(r);
    dstr(" conn="); dnum(c.connection);
    dstr(" nmodes="); dnum(c.count_modes);
    dstr(" nprops="); dnum(c.count_props);
    dstr(" nenc="); dnum(c.count_encoders);
    dstr(" encid="); dnum(c.encoder_id);
    dstr(" type="); dnum(c.connector_type);
    dstr("\n");
    if (r < 0) continue;
    if (c.connection != DRM_MODE_CONNECTED || c.count_modes == 0) continue;
    u32 n = c.count_modes > 32 ? 32 : c.count_modes;
    memset(g_modes, 0, sizeof(g_modes));
    memset(&c, 0, sizeof(c));
    c.connector_id = g_conn_ids[i];
    c.modes = (u64)g_modes;
    c.count_modes = n;
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
    dstr("  modes r2="); dnum(r); dstr(" n="); dnum(c.count_modes);
    dstr(" encid="); dnum(c.encoder_id); dstr("\n");
    if (r < 0) continue;
    u32 got = c.count_modes > 32 ? 32 : c.count_modes;
    if (got == 0) continue;
    for (u32 m = 0; m < got; m++) {
      dstr("  mode["); dnum((long)m); dstr("] ");
      dnum(g_modes[m].hdisplay); dstr("x"); dnum(g_modes[m].vdisplay);
      dstr(" clk="); dnum(g_modes[m].clock);
      dstr(" vref="); dnum(g_modes[m].vrefresh);
      dstr(" flags="); dnum(g_modes[m].flags);
      dstr(" type="); dnum(g_modes[m].type);
      dstr(" name="); dname(g_modes[m].name, 32);
      dstr("\n");
    }
    int pick = -1;
    for (u32 m = 0; m < got; m++)
      if ((g_modes[m].type & DRM_MODE_TYPE_PREFERRED) && g_modes[m].hdisplay && g_modes[m].vdisplay) { pick = (int)m; break; }
    for (u32 m = 0; m < got && pick < 0; m++)
      if (g_modes[m].hdisplay == 1080 && g_modes[m].vdisplay == 2160) { pick = (int)m; break; }
    for (u32 m = 0; m < got && pick < 0; m++)
      if (g_modes[m].hdisplay && g_modes[m].vdisplay) { pick = (int)m; break; }
    if (pick < 0) continue;
    chosen = pick;
    mode = g_modes[pick];
    chosen_conn = g_conn_ids[i];
    chosen_enc = c.encoder_id;
    break;
  }
  dstr("chosen="); dnum(chosen); dstr(" chosen_conn="); dnum((long)chosen_conn);
  dstr(" chosen_enc="); dnum((long)chosen_enc); dstr("\n");
  if (chosen < 0) { *why = "no connected connector with modes"; return -4; }
  g_chosen_conn = chosen_conn;
  g_mode = mode;

  /* encoder / crtc */
  struct drm_mode_get_encoder enc;
  memset(&enc, 0, sizeof(enc));
  u32 crtc_id = 0;
  if (chosen_enc) {
    enc.encoder_id = chosen_enc;
    r = x_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc);
    dstr("enc id="); dnum((long)chosen_enc); dstr(" r="); dnum(r);
    dstr(" crtc="); dnum((long)enc.crtc_id); dstr(" type="); dnum(enc.encoder_type);
    dstr(" poss="); dhex(enc.possible_crtcs); dstr("\n");
    if (r == 0 && enc.crtc_id) crtc_id = enc.crtc_id;
    if (r == 0 && !crtc_id) {
      for (u32 k = 0; k < nr; k++)
        if (enc.possible_crtcs & (1u << k)) { crtc_id = g_crtc_ids[k]; break; }
    }
  }
  if (!crtc_id && nr > 0) crtc_id = g_crtc_ids[0];
  dstr("crtc_id="); dnum((long)crtc_id); dstr("\n");
  if (!crtc_id) { *why = "no crtc"; return -5; }
  g_crtc_id = crtc_id;

  u32 W = mode.hdisplay, H = mode.vdisplay;
  dstr("mode "); dnum(W); dstr("x"); dnum(H);
  dstr(" clk="); dnum(mode.clock); dstr(" vref="); dnum(mode.vrefresh); dstr("\n");
  if (W == 0 || H == 0) { *why = "zero mode"; return -5; }
  g_w = W;
  g_h = H;

  /* 两块 dumb buffer + 两个 fb */
  for (int k = 0; k < 2; k++) {
    struct drm_mode_create_dumb dumb;
    memset(&dumb, 0, sizeof(dumb));
    dumb.width = W;
    dumb.height = H;
    dumb.bpp = 32;
    r = x_ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb);
    dstr("CREATE_DUMB["); dnum(k); dstr("] r="); dnum(r);
    dstr(" pitch="); dnum((long)dumb.pitch); dstr(" size="); dnum((long)dumb.size); dstr("\n");
    if (r < 0) { *why = "CREATE_DUMB fail"; return -6; }

    struct drm_mode_map_dumb map;
    memset(&map, 0, sizeof(map));
    map.handle = dumb.handle;
    r = x_ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map);
    if (r < 0) { *why = "MAP_DUMB fail"; return -7; }

    u32 *mem = (u32 *)x_mmap((long)dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (long)map.offset);
    if ((long)mem < 0 && (long)mem > -4096) { *why = "dumb mmap fail"; return -8; }

    struct drm_mode_fb_cmd2 fb;
    u32 try_fmt[2] = { DRM_FORMAT_XRGB8888, 0x34325241u /* ARGB8888 */ };
    int fb_ok = 0;
    for (int fi = 0; fi < 2 && !fb_ok; fi++) {
      memset(&fb, 0, sizeof(fb));
      fb.width = W;
      fb.height = H;
      fb.pixel_format = try_fmt[fi];
      fb.handles[0] = dumb.handle;
      fb.pitches[0] = dumb.pitch;
      fb.offsets[0] = 0;
      r = x_ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb);
      dstr("ADDFB2["); dnum(k); dstr(","); dnum(fi); dstr("] fmt="); dhex(try_fmt[fi]);
      dstr(" r="); dnum(r); dstr(" fb_id="); dnum((long)fb.fb_id); dstr("\n");
      if (r == 0) fb_ok = 1;
    }
    if (!fb_ok) { *why = "ADDFB2 fail"; return -9; }
    g_fb_id[k] = fb.fb_id;
    g_fb_mem[k] = mem;
    if (k == 0) g_pitch_px = dumb.pitch / 4;
  }
  dstr("DRM_DOUBLE_READY fb0="); dnum((long)g_fb_id[0]);
  dstr(" fb1="); dnum((long)g_fb_id[1]);
  dstr(" pitch_px="); dnum((long)g_pitch_px); dstr("\n");
  return 0;
}

static long drm_page_flip(int buf, u32 seq) {
  struct drm_mode_crtc_page_flip pf;
  memset(&pf, 0, sizeof(pf));
  pf.crtc_id = g_crtc_id;
  pf.fb_id = g_fb_id[buf];
  pf.flags = DRM_MODE_PAGE_FLIP_EVENT;
  pf.user_data = seq;
  return x_ioctl(g_drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf);
}

/* 等 page flip 完成事件（FLIP_COMPLETE=2），最多等 timeout_ms */
static int drm_wait_flip(u32 seq, int timeout_ms) {
  u8 buf[256];
  for (int w = 0; w <= timeout_ms; w++) {
    long n = x_read(g_drm_fd, buf, sizeof(buf));
    if (n > 0) {
      long pos = 0;
      while (pos + 8 <= n) {
        u32 typ = *(u32 *)(buf + pos);
        u32 len = *(u32 *)(buf + pos + 4);
        if (len < 8 || pos + (long)len > n) break;
        if (typ == 2 && len >= 32) {
          u64 ud = *(u64 *)(buf + pos + 8);
          if (ud == (u64)seq) return 0;
        }
        pos += (long)len;
      }
    } else if (n < 0 && n != -11) {
      return (int)n;
    }
    sleep_ms(1);
  }
  return -1;
}

/* ================================================================== 输入设备与子进程 */
#define WEM_IOR(type, nr, size) \
  ((((u32)2) << 30) | (((u32)(size)) << 16) | (((u32)(type)) << 8) | ((u32)(nr)))
#define EVIOCGNAME(len) WEM_IOR('E', 0x06, len)
#define EVIOCGBIT(ev, len) WEM_IOR('E', 0x20 + (ev), len)
#define EVIOCGABS(axis) WEM_IOR('E', 0x40 + (axis), sizeof(struct input_absinfo))

#define EV_SYN 0
#define EV_KEY 1
#define EV_ABS 3
#define ABS_MT_SLOT 0x2f
#define ABS_MT_POSITION_X 0x35
#define ABS_MT_POSITION_Y 0x36
#define ABS_MT_TRACKING_ID 0x39
#define BTN_TOUCH 0x14a
#define KEY_VOLUMEDOWN 114
#define KEY_VOLUMEUP 115
#define KEY_POWER 116

struct input_absinfo { i32 value, minimum, maximum, fuzz, flat, resolution; };
struct input_event_raw { i64 sec, usec; u16 type, code; i32 value; };

#define MAX_KEY_FDS 8
static long g_touch_fd = -1;
static long g_key_fds[MAX_KEY_FDS];
static int g_key_idx[MAX_KEY_FDS];
static int g_key_count = 0;
static int g_touch_idx = -1;
static s32 g_tminx, g_tmaxx, g_tminy, g_tmaxy;
static int g_pipe_r = -1, g_pipe_w = -1;
static u8 g_child_stack[64 * 1024] __attribute__((aligned(16)));
static long g_child_pid = -1;

struct p1_msg { u32 kind; u32 code; s32 x; s32 y; }; /* 1 down, 2 move, 3 up, 4 key */

static int scale_c(s32 v, s32 mn, s32 mx, int span) {
  i64 d = (i64)mx - (i64)mn;
  if (d <= 0) return 0;
  i64 o = ((i64)v - (i64)mn) * (i64)span / d;
  if (o < 0) o = 0;
  if (o > span) o = span;
  return (int)o;
}

static void dump_file_brief(const char *path, int maxlen) {
  long fd = x_open(path, O_RDONLY);
  if (fd < 0) { dstr("read "); dstr(path); dstr(" fail\n"); return; }
  char b[256];
  int total = 0;
  for (;;) {
    long n = x_read(fd, b, sizeof(b));
    if (n <= 0) break;
    for (long i = 0; i < n && total < maxlen; i++) {
      char c = b[i];
      if (c == '\r') continue;
      char t[2]; t[0] = c; t[1] = 0;
      dput(t);
      total++;
    }
  }
  x_close(fd);
  if (total > 0 && dbg_len > 0 && dbg[dbg_len - 1] != '\n') dstr("\n");
}

static int keybit_present(const u8 *kb, int code) {
  return (kb[code / 8] >> (code % 8)) & 1;
}

static void scan_input(void) {
  g_key_count = 0;
  for (int j = 0; j < MAX_KEY_FDS; j++) { g_key_fds[j] = -1; g_key_idx[j] = -1; }
  dump_file_brief("/proc/bus/input/devices", 5000);
  for (int i = 0; i < 16; i++) {
    char path[32];
    int q = 0;
    const char *pre = "/dev/input/event";
    while (*pre) path[q++] = *pre++;
    if (i >= 10) path[q++] = (char)('0' + i / 10);
    path[q++] = (char)('0' + i % 10);
    path[q] = 0;
    long fd = x_open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) continue;
    char nm[96];
    memset(nm, 0, sizeof(nm));
    long l = x_ioctl(fd, EVIOCGNAME(95), nm);
    if (l < 0) nm[0] = 0;
    nm[95] = 0;
    u8 bits[8];
    memset(bits, 0, sizeof(bits));
    x_ioctl(fd, EVIOCGBIT(0, 8), bits);
    dstr("ev"); dnum(i); dstr(" name="); dname(nm, 64);
    dstr(" b0="); dhex(bits[0]);
    int keep = 0;
    if ((bits[0] & (1u << EV_ABS)) && g_touch_fd < 0) {
      u8 ab[8];
      memset(ab, 0, sizeof(ab));
      x_ioctl(fd, EVIOCGBIT(EV_ABS, 8), ab);
      if ((ab[6] & ((1u << 5) | (1u << 6))) == ((1u << 5) | (1u << 6))) {
        struct input_absinfo ax, ay;
        memset(&ax, 0, sizeof(ax));
        memset(&ay, 0, sizeof(ay));
        long r1 = x_ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax);
        long r2 = x_ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
        dstr(" abs mt r="); dnum(r1); dstr("/"); dnum(r2);
        dstr(" x="); dnum(ax.minimum); dstr("-"); dnum(ax.maximum);
        dstr(" y="); dnum(ay.minimum); dstr("-"); dnum(ay.maximum);
        if (r1 == 0 && r2 == 0 && ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
          g_touch_fd = fd;
          g_touch_idx = i;
          g_tminx = ax.minimum; g_tmaxx = ax.maximum;
          g_tminy = ay.minimum; g_tmaxy = ay.maximum;
          keep = 1;
          dstr(" TOUCH");
        }
      }
    }
    if ((bits[0] & (1u << EV_KEY)) && i != g_touch_idx) {
      u8 kb[32];
      memset(kb, 0, sizeof(kb));
      x_ioctl(fd, EVIOCGBIT(EV_KEY, 32), kb);
      int has_d = keybit_present(kb, KEY_VOLUMEDOWN);
      int has_u = keybit_present(kb, KEY_VOLUMEUP);
      int has_p = keybit_present(kb, KEY_POWER);
      dstr(" k114="); dnum(has_d); dstr(" k115="); dnum(has_u); dstr(" k116="); dnum(has_p);
      if ((has_d || has_u || has_p) && g_key_count < MAX_KEY_FDS) {
        g_key_fds[g_key_count] = fd;
        g_key_idx[g_key_count] = i;
        g_key_count++;
        keep = 1;
        dstr(" KEYS");
      }
    }
    dstr("\n");
    if (!keep) x_close(fd);
  }
  dstr("input touch_idx="); dnum(g_touch_idx); dstr(" key_count="); dnum(g_key_count);
  for (int j = 0; j < g_key_count; j++) { dstr(" key_idx="); dnum(g_key_idx[j]); }
  dstr(" xrange="); dnum(g_tminx); dstr("-"); dnum(g_tmaxx);
  dstr(" yrange="); dnum(g_tminy); dstr("-"); dnum(g_tmaxy); dstr("\n");
}

__attribute__((used, noinline)) static void input_child_loop(void) {
  int slot = 0, pressed = 0, pend_down = 0, pend_up = 0;
  s32 rawx = -1, rawy = -1;
  int lastx = -1, lasty = -1;
  for (;;) {
    int had = 0;
    if (g_touch_fd >= 0) {
      u8 b[24 * 16];
      long n = x_read(g_touch_fd, b, sizeof(b));
      if (n > 0) {
        had = 1;
        for (long off = 0; off + 24 <= n; off += 24) {
          u16 type = *(u16 *)(b + off + 16);
          u16 code = *(u16 *)(b + off + 18);
          i32 val = *(i32 *)(b + off + 20);
          if (type == EV_ABS) {
            if (code == ABS_MT_SLOT) slot = val;
            if (slot == 0) {
              if (code == ABS_MT_TRACKING_ID) {
                if (val >= 0) {
                  if (!pressed) { pressed = 1; pend_down = 1; }
                } else {
                  if (pressed || pend_down) { pressed = 0; pend_down = 0; pend_up = 1; }
                }
              } else if (code == ABS_MT_POSITION_X) {
                rawx = val;
              } else if (code == ABS_MT_POSITION_Y) {
                rawy = val;
              }
            }
          } else if (type == EV_KEY) {
            if (code == BTN_TOUCH) {
              if (val) {
                if (!pressed) { pressed = 1; pend_down = 1; }
              } else if (pressed || pend_down) {
                pressed = 0; pend_down = 0; pend_up = 1;
              }
            } else if (val == 1 && (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN || code == KEY_POWER)) {
              struct p1_msg m;
              m.kind = 4; m.code = code; m.x = 0; m.y = 0;
              x_write(g_pipe_w, &m, sizeof(m));
            } else if (val == 0 && (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN || code == KEY_POWER)) {
              struct p1_msg m;
              m.kind = 5; m.code = code; m.x = 0; m.y = 0;
              x_write(g_pipe_w, &m, sizeof(m));
            }
          } else if (type == EV_SYN && code == 0) {
            if (slot == 0) {
              if (pend_up) {
                if (lastx >= 0) {
                  struct p1_msg m;
                  m.kind = 3; m.code = 0;
                  m.x = lastx;
                  m.y = lasty;
                  x_write(g_pipe_w, &m, sizeof(m));
                }
                pend_up = 0;
                lastx = lasty = -1;
              }
              if (pressed && rawx >= 0 && rawy >= 0) {
                int px = scale_c(rawx, g_tminx, g_tmaxx, 1079);
                int py = scale_c(rawy, g_tminy, g_tmaxy, 2159);
                if (pend_down || lastx < 0) {
                  struct p1_msg m;
                  m.kind = 1; m.code = 0; m.x = px; m.y = py;
                  x_write(g_pipe_w, &m, sizeof(m));
                  pend_down = 0;
                } else if (px != lastx || py != lasty) {
                  struct p1_msg m;
                  m.kind = 2; m.code = 0; m.x = px; m.y = py;
                  x_write(g_pipe_w, &m, sizeof(m));
                }
                lastx = px; lasty = py;
              }
            }
          }
        }
      }
    }
    for (int k = 0; k < g_key_count; k++) {
      long kfd = g_key_fds[k];
      if (kfd < 0) continue;
      u8 b[24 * 8];
      long n = x_read(kfd, b, sizeof(b));
      if (n > 0) {
        had = 1;
        for (long off = 0; off + 24 <= n; off += 24) {
          u16 type = *(u16 *)(b + off + 16);
          u16 code = *(u16 *)(b + off + 18);
          i32 val = *(i32 *)(b + off + 20);
          if (type == EV_KEY &&
              (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN || code == KEY_POWER)) {
            struct p1_msg m;
            m.kind = (val == 1) ? 4 : ((val == 0) ? 5 : 0);
            if (m.kind) {
              m.code = code; m.x = 0; m.y = 0;
              x_write(g_pipe_w, &m, sizeof(m));
            }
          }
        }
      }
    }
    if (!had) sleep_ms(4);
  }
}

static void start_input_child(void) {
  int fds[2];
  memset(fds, 0, sizeof(fds));
  long r = sc6(SYS_pipe2, (long)fds, O_NONBLOCK, 0, 0, 0, 0);
  if (r < 0) {
    dstr("pipe2 fail="); dnum(r); dstr("\n");
    return;
  }
  g_pipe_r = fds[0];
  g_pipe_w = fds[1];
  unsigned long sp = (unsigned long)(g_child_stack + sizeof(g_child_stack));
  sp &= ~15UL;
  register long x0 __asm__("x0") = 17; /* SIGCHLD */
  register long x1 __asm__("x1") = (long)sp;
  register long x8 __asm__("x8") = SYS_clone;
  __asm__ __volatile__(
      "svc #0\n"
      "cbnz x0, 1f\n"
      "bl input_child_loop\n"
      "mov x8, #93\n"
      "mov x0, #0\n"
      "svc #0\n"
      "1:\n"
      : "+r"(x0)
      : "r"(x1), "r"(x8)
      : "x2", "x3", "x4", "memory", "cc");
  long pid = x0;
  g_child_pid = pid;
  dstr("input_child pid="); dnum(pid); dstr("\n");
  if (pid > 0) {
    x_close(g_pipe_w); g_pipe_w = -1;
    if (g_touch_fd >= 0) { x_close(g_touch_fd); g_touch_fd = -1; }
    for (int k = 0; k < MAX_KEY_FDS; k++)
      if (g_key_fds[k] >= 0) { x_close(g_key_fds[k]); g_key_fds[k] = -1; }
  } else {
    g_pipe_r = -1;
    x_close(fds[0]); x_close(fds[1]);
  }
}
