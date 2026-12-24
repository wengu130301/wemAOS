/* wemAOS P3 硬件/平台钩子：设备端在 p3/tail.c 实现，主机模拟在 p3/host/sim.c 实现 */
#ifndef P3_HW_H
#define P3_HW_H
static int hw_open_userdata(u64 *bytes_out, int *persist_out);
static void hw_set_brightness(int pct);
static void hw_battery(int *pct, int *chg);
static u64 hw_epoch(void);
static int hw_power_off(void);
static int hw_reboot(void);
static int hw_reboot_recovery(void);   /* 写 misc BCB 并重启进 recovery 分区 */
static int hw_reboot_fastboot(void);   /* 重启进 fastboot */
static void hw_persist_log(void);
/* 联网时间 / 网络 */
static int hw_set_epoch(i64 epoch);          /* 设置系统时间（设备 clock_settime / 主机模拟） */
static int hw_read_state(char *buf, int cap);/* 读取后台联网状态文件 */
static i64 hw_ntp_now(char *server, int cap); /* 立即做一次 NTP 查询，成功返回 epoch */
static int hw_net_retry(void);               /* 重新拉起网络并配置路由/DNS，成功返回 0 */
static int hw_net_down(void);                /* 关闭 USB 联网：解绑 NCM gadget 并清空联网状态 */
static int hw_pstore_read(char *out, int cap); /* 读取 pstore 中上次内核崩溃记录（优先 dmesg，取尾部） */
/* 稳定性：把联网/抓取等设备相关重活隔离到子进程，PID 1 只做文件读取；
 * 子进程崩溃只影响当前操作（显示错误），不会再让 init 退出导致内核 panic 重启。 */
static long proc_spawn(void (*fn)(void));    /* 启动工作子进程：>0 pid；<0 失败（主机端用 fork 真实隔离） */
static int proc_reap(long pid, int *status_out); /* 非阻塞回收：1=已退出（status 为 wait4 原始状态），0=仍在运行 */
static void proc_kill(long pid);             /* 超时后强杀子进程 */
static u64 hw_mono_ms(void);                 /* 单调毫秒计时（用于子进程等待上限） */
static void hw_sleep_ms(int ms);             /* 真实休眠（设备 nanosleep / 主机 usleep） */
static int hw_tmp_write_atomic(const char *name, const void *buf, int len); /* /tmp/name 原子写入（tmp+rename） */
static int hw_tmp_read(const char *name, void *buf, int cap);               /* 读 /tmp/name，返回长度，失败 -1 */
static void hw_tmp_remove(const char *name); /* 删除 /tmp/name */
#ifdef WEM_HOST_BUILD
static void sh_sim_worker_crash(const char *which); /* 主机测试用：按环境变量让子进程崩溃，验证隔离 */
#else
#define sh_sim_worker_crash(which) ((void)0)
#endif
#endif
