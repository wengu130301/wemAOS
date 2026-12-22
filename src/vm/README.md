# wemVM —— wemAOS 应用测试虚拟机

在 macOS / Linux / Windows 上直接跑 wemAOS 的完整外壳 + Wemthon 解释器，
从目录加载 `.wpy` 应用，渲染帧、截图、报告脚本错误。**写 `.wpy` 的人不需要真机就能验证。**

- 设备端代码一行没改：wemVM 和 `p3/host/sim.c` 共用同一份 `p1/p2/p3` 源码。
- `p3/host/sim.c` 是回归测试宿主（22+1 个写死场景）；wemVM 是给应用作者用的通用宿主。

应用格式见 [`../../docs/wpy-format.md`](../../docs/wpy-format.md)，
语言本身见 [`../../docs/wemthon-syntax.md`](../../docs/wemthon-syntax.md)。

---

## 一、构建

### macOS / Linux

```bash
sh vm/build.sh          # 产物 vm/build/wemvm
```

需要 `clang`（或 `gcc`，用 `CC=gcc sh vm/build.sh`）和 `python3`。无第三方依赖。

### Windows（在 macOS / Linux 上交叉编译出 `wemvm.exe`）

```bash
sh vm/build_win.sh                       # 用 PATH 里的 zig
sh vm/build_win.sh /path/to/zig          # 或指定 zig 可执行文件
```

需要 [zig](https://ziglang.org/download/)（单个二进制，自带 mingw-w64 的 Windows 头文件和库；
不需要装 1–2GB 的 mingw-w64）。

**在 Windows 上原生编译**也可以，只要用 mingw-w64 或 MSVC 的 clang：

```bat
clang -O2 -DWEM_HOST_BUILD -DP3_HOST -I vm -I p3 -I p3/build -I p2 -I p2/interp -I p2/font ^
  vm\wemvm.c vm\build\font_blob_win.S -o wemvm.exe -lbcrypt -lws2_32
```

（先跑一次 `python vm/mkfont.py <项目根> win vm/build/font_blob_win.S` 生成字体汇编。）

---

## 二、用法

```bash
wemvm [选项]
```

| 选项 | 说明 |
|---|---|
| `--apps <dir>` | 从目录加载 `*.wpy`（默认 `./apps`；目录里的 `lib.wpy` 自动前置到每个应用） |
| `--no-apps` | 不加载外部应用，只跑内置系统应用 |
| `--run <id>` | 启动后直接打开指定应用 |
| `--frames <n>` | 启动后模拟的帧数（默认 60，每帧 16ms） |
| `--script <file>` | 执行输入脚本（见 §四） |
| `--shot <dir>` | 截图输出目录（默认 `./shots`）；给了就在 `boot` / `run` / `final` 各截一张 |
| `--shot-every <n>` | 每 n 帧额外截一张（`f0000.bmp` 起） |
| `--data <file>` | 数据镜像路径（默认 `./wemvm_data.img`，64MB） |
| `--fresh` | 清空数据区（模拟首次开机） |
| `--list` | 列出应用后退出 |
| `--check` | 逐个真实加载校验应用，报告脚本错误 |
| `-q` | 安静模式 |
| `-h`, `--help` | 帮助 |

**退出码 = 失败项数量**（0 = 全部通过），可直接用在 CI 里。

### 三个最常用的

```bash
# 1. 校验：逐个真加载，报错带行号和函数名
wemvm --apps myapps --check

# 2. 看一眼：跑起来并截图
wemvm --apps myapps --run demo --frames 30 --shot shots

# 3. 列一下装了什么
wemvm --apps myapps --list
```

### 输出长什么样

```
[app] OK   demo.wpy         id=demo         bytes=584
[app] SKIP Bad Name.wpy (id 只能含 a-z 0-9 _ -)
[vm] 已加载 1 个应用，跳过 1 个；启动器现有 9 个应用
[chk] demo OK
[err] bad line=4 fn=on_frame msg=未定义的变量: undefined_thing
[shot] shots/final.bmp
[state] end cur=demo home=0 err=0 kb=0 apps=9 files=10
RESULT PASS fails=0
```

`[err]` 行给的是**文件名对应的 id、行号、出错函数、解释器原文**——和真机错误页同一套信息。

截图是 24bit BMP（1080×2160），Windows 和 macOS 都能直接双击打开。

---

## 三、应用目录约定

```
myapps/
  lib.wpy        # 可选：存在就自动拼到每个应用最前面（与内置系统应用的构建方式一致）
  demo.wpy       # 文件名去掉 .wpy 就是应用 id → id = demo
  my-app.wpy     # id = my-app（只允许 a-z 0-9 _ -，长度 1-12）
```

- 文件名**必须**匹配 `[a-z0-9_-]{1,12}`，否则跳过并报告。
- 不能和系统应用重名（`home` `settings` `clock` `notes` `calc` `files` `browser` `diag`）。
- 单文件 ≤ 128KB（含前置的 `lib.wpy`）。
- 加载用 `wemfs_seed()`：**内容没变就不重写**，反复启动不会泄漏数据区。

> ⚠️ 真机 U 盘侧载**不会**给你拼 `lib.wpy`。应用如果用了 lib 里的函数，
> 上真机前要么把函数抄进文件，要么只用内置函数。

---

## 四、输入脚本

每行一条指令，`#` 开头是注释。用于自动化点按 / 输入 / 截图。

```
# 打开应用
launch demo
wait 500
shot demo_01

# 点一下屏幕
tap 838 1054
wait 300

# 键盘输入
text hello world
wait 200

# 回到启动器
home
state after_home
```

| 指令 | 说明 |
|---|---|
| `wait <ms>` | 推进模拟时间（按 16ms 一帧） |
| `tap <x> <y>` | 按下 + 抬起 |
| `down` / `move` / `up` `<x> <y>` | 单独的触摸事件 |
| `key <code>` / `keyup <code>` | 物理键 |
| `text <字符串>` | 走 `app_event_text`（等价于键盘输入后确定） |
| `launch <id>` | 打开应用 |
| `home` | 回到启动器 |
| `shot <name>` | 截一张 `<shot目录>/<name>.bmp` |
| `state [tag]` | 打印外壳状态 |

脚本跑完后再截一张 `final.bmp`（如果给了 `--shot`）。

---

## 五、环境变量

| 变量 | 作用 |
|---|---|
| `WEMVM_TMP` | 临时目录（worker 结果文件）。默认 `/tmp/wemvm`，Windows 是 `%TEMP%\wemvm` |
| `WEMVM_REAL_NET` | 设了才真发网络请求（默认用假数据，测试可离线） |
| `WEMVM_NTP_FAIL=1` | 让 NTP 对时失败 |
| `WEMVM_NET_STATE` | 网络状态文件路径 |
| `WEMVM_NOBAT=1` | 模拟电量读不到 |
| `WEMVM_EPOCH_BASE` | 模拟时钟的起始 epoch |
| `WEMVM_WORKER_CRASH=<name>` | 让指定 worker 崩溃，验证隔离（**仅 POSIX**，见 §六） |

---

## 六、平台差异（重要，别踩）

| 项 | macOS / Linux | Windows |
|---|---|---|
| worker 执行方式 | `fork` 子进程 | `CreateThread` 线程 |
| worker 崩溃 | 只杀子进程，主进程存活 | **会带走整个 wemVM** |
| `WEMVM_WORKER_CRASH` | 生效（真崩） | 空操作，只打一行说明 |
| 随机数 | `arc4random_buf` | `BCryptGenRandom`（失败时退化为 xorshift） |
| `udisk_install` | 可用 | **不安全**：它的校验会重置共享的 VM |

**为什么 Windows 用线程**：`web_fetch_worker` / `ntp_sync_worker` / `ud_val_worker` 都读父进程的全局变量
（`g_web_req_url`、`g_ntp_need_bringup`、`g_ud_src` …）。`CreateProcess` 重新拉起自己拿不到这些状态，
所以只能退到线程——代价就是丢掉崩溃隔离。

因此 wemVM **不走 `ud_validate` 那条路**，自己实现了目录加载器（`vm_load_apps`），
校验改成装入后逐个 `shell_launch` 真加载一遍。

---

## 七、让 Windows 版编过，踩到的三个真实移植坑

Win64 是 **LLP64**：`long` 只有 32 位，`unsigned long` 也是。项目源码里有三处依赖 LP64，
在 aarch64 Linux / macOS 上一直是对的，编 Windows 才暴露。都已修好，**改法对设备端是空操作**。

| 位置 | 原来 | 问题 | 现在 |
|---|---|---|---|
| `p2/interp/wm_core.c` | `wm_mix((u64)(unsigned long)o)` | 对象指针截成 32 位再展宽 → **对象哈希碰撞，字典查找出错** | `wm_mix((u64)o)` |
| `p2/canvas.c` | `((unsigned long)row & 7u) == 0` | 对齐判断被截断 → 误判后走未对齐 8 字节写（UB） | `((u64)row & 7u) == 0` |
| 主机端 `i64` | `typedef long i64` | epoch 时间戳 / 毫秒计数**全部溢出**（`netcore.h` 里有 `ep < 2500000000LL`） | `typedef long long i64`（只在 `vm/wplat.h`，设备端不动） |

**注意：不能用 `size_t` 修前两处。** 设备端是 `-ffreestanding -nostdlib`，没有 `<stddef.h>`，
`size_t` 未定义——第一版就是这么改的，直接把设备端编译弄坏了。`u64`（`unsigned long long`）
是内建类型，三个平台都是 64 位，不需要任何头文件。

`p3/host/sim.c` 里的 `typedef long i64` 在 macOS / Linux 上等价，**不要照抄去编 Windows**。

---

## 八、目录

```
vm/
  wplat.h        平台层：类型 + Win32 缺的 POSIX 面（pread/pwrite、arc4random_buf、mkdir）
  wemvm.c        VM 主程序：平台实现 + 目录加载 + 截图 + 脚本 + main
  mkfont.py      生成字体 blob 汇编（mac/linux/win 三种 section 指令）
  build.sh       macOS / Linux 构建
  build_win.sh   交叉编译 Windows
  apps/          示例应用（demo.wpy）
  build/         构建产物（wemvm / wemvm.exe / font_blob*.S）
```

对项目源码的唯一改动：`p3/net/net_os.h` 在 `WEM_HOST_BUILD` 里加了一个 `_WIN32` 分支
（Winsock2 实现 `n_socket` / `n_poll1` / `n_connect_wait` / `n_send_wait` / `n_recv_wait` / `n_close`）。
设备端分支和 POSIX 主机分支都没动。
