# `.wpy` 应用格式说明

> wemAOS（闻瓷）用户应用的完整格式约定。语言本身（语法、内置函数、类型方法、运算符）
> 见 [`wemthon-syntax.md`](./wemthon-syntax.md)，本文只讲**一个 `.wpy` 应用
> 是什么、怎么命名、怎么跑、有什么硬限制**。
>
> 本文所有数值都从源码核对过，来源标在每节末尾。

---

## 一、什么是 `.wpy` 应用

一个 `.wpy` 应用就是**一个 UTF-8 纯文本文件**，里面是用 Wemthon 写的脚本。

- Wemthon 是自研的最小 Python 子集字节码虚拟机（纯 C、无 libc）。
- **运行时编译**：加载时把源码编成字节码立即执行，不是构建期预编译。所以改完文件就能跑，不用重新构建镜像。
- 语法长得像 Python，但**只有语法参考里写到的那些特性**。没有的就是没有，不要按 CPython 习惯写。

单个应用 = 单个文件。没有多文件项目、没有包管理、没有 import 别的 `.wpy`（库函数怎么带见 §五）。

---

## 二、文件与命名

### 1. 编码与扩展名

| 项 | 要求 |
|---|---|
| 编码 | UTF-8（无 BOM） |
| 扩展名 | `.wpy` |
| 换行 | LF 或 CRLF 均可 |
| 标识符 | 只能 ASCII `[A-Za-z_][A-Za-z0-9_]*`，**不能用中文做变量名**；中文只能出现在字符串里 |

### 2. 显示名：头部 `# name:`

系统从**文件开头连续的注释/空行**里找 `name:`，用作启动器上的显示名：

```python
# name:我的应用
# 这里可以继续写说明注释
# 遇到第一行正文代码就停止扫描

st = {"n": 0}
```

规则：

- 只扫开头，**最多前 400 行**；遇到第一行非注释、非空行的代码即停止。
- `name:` 后面允许有空格/制表符，值取到行尾（去掉尾部空白）。
- 找不到 `name:` 时，显示名回退为应用 id。
- 值可以是中文；显示名第一个 UTF-8 字符被用作启动器图标字形（单字）。

> 来源：`p3/system.c` 的 `sh_name_from_src()`。

### 3. 应用 id

**文件名去掉 `.wpy` 就是应用 id**（侧载安装器负责改名成 `u.<id>.wpy` 存进数据区）。

id 必须匹配：

```
[a-z0-9_-]{1,12}
```

| 允许 | 禁止 |
|---|---|
| 小写字母 `a-z` | 大写字母 |
| 数字 `0-9` | 空格、点、中文 |
| 下划线 `_`、连字符 `-` | 长度 0 或超过 12 |

另外：**不得与系统应用重名**。系统应用 id 是固定的 8 个：
`home` `settings` `clock` `notes` `calc` `files` `browser` `diag`。
（`home` 是启动器本身。）

不合规的文件名会被安装器跳过并报告，不会装进去。

> 来源：`p3/system.c` 的 `sh_valid_id()`、`g_systab[]`；`p3/udisk.h` 的扫描逻辑。

---

## 三、生命周期钩子

顶层代码在编译后**立即执行**（相当于 `main`），之后由钩子驱动。没有定义的钩子不会被调用。

| 钩子 | 签名 | 何时调用 |
|---|---|---|
| `on_start()` | 无参 | 顶层代码执行完后调用一次 |
| `on_frame(t)` | `t` = 启动后毫秒数 | 每帧（驱动重绘） |
| `on_down(x, y)` | 触点按下 | 触摸事件 |
| `on_move(x, y)` | 触点移动 | 触摸事件 |
| `on_up(x, y)` | 触点抬起 | 触摸事件 |
| `on_key(code)` | 按键码 | 物理键（音量等） |
| `on_input(text)` | 键盘确认后的文本 | `wem.input()` 弹出输入框并确认后 |

**调用超时**：`on_frame` 800ms、其余事件钩子 500ms。超时按失败处理（进错误页）。

> 来源：`p3/app.c` 的 `app_load()` / `app_event()` / `app_event_text()`。

---

## 四、屏幕、颜色与数据

### 1. 屏幕

逻辑分辨率固定 **1080 × 2160**，坐标原点左上，单位像素。`wem.width` / `wem.height` 可读。

### 2. 颜色

颜色是 **0xAARRGGBB 的整数**（不是元组）：

```python
COL_BG   = 0xFF0B0C10   # 不透明深墨
COL_TEXT = 0xFFF3EFE4   # 不透明暖白
COL_ACC  = 0xFFE1552A   # 不透明朱砂
```

也可用 `wem.rgb(r, g, b)` / `wem.rgba(r, g, b, a)` 生成。

### 3. 应用数据

每个应用有**独立的数据命名空间**，落到底层 wemfs，掉电不丢。

- 实际文件名：`d.<appid>.<name>`
- 你传给 API 的只是 `<name>`，系统自动加前缀
- `<name>` 只能含 `[a-z0-9_-]`
- `2 + len(appid) + 1 + len(name) ≤ 31`，超了读写直接失败

API：`wem.file_write` / `wem.file_read` / `wem.file_list` / `wem.file_delete`。

```python
wem.file_write("notes", "第一条")     # 实际存 d.demo.notes
s = wem.file_read("notes")
wem.file_list()                      # 返回 ["notes", ...]，前缀已剥掉
wem.file_delete("notes")
```

> 来源：`p3/system.c` 的 `sh_data_validate()` / `shell_fs_*_app()`。

---

## 五、库函数（`lib.wpy`）

wemAOS 内置系统应用共用一个 `p3/apps/lib.wpy`（`dget` / `fit` 等安全辅助函数），
构建时由 `p3/make_sources.py` 拼在每个系统应用源码**最前面**。

**用户应用不会自动带上它**，两条路径行为不同，必须知道：

| 运行方式 | `lib.wpy` | 说明 |
|---|---|---|
| **wemVM** | **自动前置** | 应用目录里有 `lib.wpy` 就拼到每个应用最前面 |
| **真机 U 盘侧载** | **不前置** | 侧载器只装你给的那一个文件 |
| **打进 boot 镜像** | 跟随 `make_sources.py` | 系统应用列表里的会拼；`NO_LIB` 里的不拼 |

所以：**你的应用如果用了 `dget` / `fit` 这类 lib 里的函数，真机侧载会报「未定义的变量」。**
要么自己把用到的函数抄进文件里，要么只用内置函数。

wemVM 的自动前置是为了让开发期和系统应用一致；**上真机前请确认应用不依赖 lib**。

> 来源：`p3/make_sources.py` 的 `NO_LIB`；`vm/wemvm.c` 的 `vm_load_apps()`。

---

## 六、硬限制

超了会**直接编译失败或运行失败**，不是静默降级。

### 1. 文件与存储

| 限制 | 数值 | 错误信息 |
|---|---|---|
| 单个 `.wpy` 源码 | **128 KB**（`WEMFS_MAX_FILE`） | 「文件过大」 |
| 数据区文件总数 | **256**（`WEMFS_MAX_FILES`） | 「文件表已满」 |
| 数据区文件名 | ≤ 31 字节，字符集 `[A-Za-z0-9._-]` | 「文件名非法」 |
| wemVM 数据镜像 | 64 MB | 「存储空间不足」 |

注意 wemfs 是**日志式、覆盖写不回收旧块**：反复改写同一个文件会泄漏空间，容量够大但不是无限的。

### 2. 解释器

| 限制 | 数值 | 错误信息 |
|---|---|---|
| 每个 proto 常量表 | 2048 | 「常量过多」 |
| 局部变量 / 每函数 | 64 | |
| 函数参数 | 12 | 「参数过多」 |
| 调用实参 | 200 | 「参数过多」 |
| 函数嵌套 | 12 | 「函数嵌套过深」 |
| 循环嵌套 | 16 | 「循环嵌套过深」 |
| 每循环 `break` 数 | 32 | |
| `if/elif` 链 | 32 | 「elif 过多」 |
| `global` 声明 / 函数 | 24 | |
| 标识符长度 | 64 | 「标识符过长」 |
| 单 token 字符串 | **250 字节** | 静默截断 |
| 函数名记录 | 23 字符 | 截断存储 |
| 栈深 | 256 | |
| 调用帧 | 48 | |
| 缩进栈 | 62 层 | 「缩进过深」 |
| 列表元素 | 65000 | |
| 字典键值对 | 32000 | |
| GC 根数组 | 128 | 运行期保护 |
| 堆 | 8 MB 对象堆 + 4 MB arena | |

**单个字符串字面量超 250 字节会被静默截断**——长文本请用 `+` 拼接。

> 来源：`p3/wemfs.c` 顶部宏；`p2/interp/wm_compile.c` / `wm_core.c` / `wemthon.h`。

---

## 七、怎么跑

### 方式 1：wemVM（推荐，开发期用）

在 macOS / Windows / Linux 上直接跑，不用真机。见 [`src/vm/README.md`](../src/vm/README.md)。

```bash
vm/build/wemvm --apps 你的目录 --check              # 逐个校验，报错带行号
vm/build/wemvm --apps 你的目录 --run demo --shot shots   # 跑起来并截图
```

### 方式 2：真机 U 盘侧载

1. 把 `.wpy` 放进 U 盘的**根目录**。支持的文件系统：**FAT32 / exFAT / ext4**
   （内核开了 `vfat` / `exfat` / `sdfat` / `ext4`；**NTFS 不支持**）
2. 手机上：设置 → U盘安装应用 → 扫描安装
3. 破损文件会被编译校验拦下并回显错误原文；不合规文件名直接跳过
4. macOS 会在 FAT/exFAT 盘上生成 `._xxx.wpy` 伴生文件，它也会被扫到，
   但 id 含 `.` 不合规 → 侧载器跳过并在日志打一行 `ud: skip bad name`。**无害**。

### 方式 3：打进 boot 镜像

放进 `p3/apps/`，在 `p3/make_sources.py` 的 `APPS` 列表里加 id，然后 `sh p3/rebuild.sh`。
这条路的应用会跟着镜像走，且**会**被拼上 `lib.wpy`。

---

## 八、常见错误对照

| 错误信息 | 含义 |
|---|---|
| 未定义的变量: xxx | 用了没定义的名字；或依赖了 `lib.wpy` 里的函数但没带 lib（见 §五） |
| 缩进过深 / 缩进不匹配 | 缩进超过 62 层，或空格/tab 混用导致层级对不上 |
| 常量过多 | 单个 proto 的常量表超 2048 |
| 参数过多 | 函数参数超 12，或调用实参超 200 |
| 标识符过长 | 变量/函数名超 64 字符 |
| 文件过大 | 源码超 128 KB |
| 文件名非法 | 数据区文件名含非法字符或超 31 字节 |
| 存储空间不足 | wemfs 数据区写满 |

完整错误原文表见 [`wemthon-syntax.md`](./wemthon-syntax.md) §十二。

---

## 九、最小可运行示例

```python
# name:演示
st = {"n": 0}

def in_rect(x, y, rx, ry, rw, rh):
    if x < rx or x > rx + rw:
        return False
    if y < ry or y > ry + rh:
        return False
    return True

def on_start():
    wem.log("demo started")

def on_frame(t):
    st["n"] += 1
    wem.clear(0xFF0B0C10)
    wem.round_rect(60, 260, 960, 620, 48, 0xFF15171D)
    wem.text(120, 340, "Hello wemthon", 32, 0xFFF3EFE4)
    wem.text(120, 420, "帧数 " + str(st["n"]), 16, 0xFF3FB6A8)
    wem.text(120, 470, "时间 " + sys.clock_sec(), 16, 0xFF8F8A80)
    wem.text(120, 520, "电量 " + str(sys.battery()) + "%", 16, 0xFF8F8A80)

def on_down(x, y):
    if in_rect(x, y, 120, 600, 400, 120):
        sys.toast("点到了")

def on_input(text):
    st["last"] = text
```

存成 `demo.wpy`，`wemvm --apps . --run demo --shot shots` 即可看到画面。

---

## 十、API 速查

完整签名与说明见 [`wemthon-syntax.md`](./wemthon-syntax.md) §九 / §十。

**`wem.*`（绘图 / 数学 / 交互 / 文件）**
`clear` `rect` `round_rect` `circle` `ring` `line` `glow` `text` `bigtext` `big_width`
`text_width` `rgb` `rgba` `sin` `cos` `log` `quit` `input` `toast`
`file_read` `file_write` `file_delete` `file_list` `icon` `logo`

**`sys.*`（系统）**
时间：`clock` `clock_sec` `date` `date_cn` `weekday` `now_ms` `epoch`
电量与设置：`battery` `charging` `brightness` `set_brightness`
存储与应用：`get` `set` `storage` `list_apps` `launch` `uninstall` `fs_list` `fs_read` `fs_delete`
提示：`toast` `version`
网络：`web_get` `net_status` `ntp_sync` `wifi_scan` `wifi_connect` `wifi_disconnect`
`wifi_status` `cell_status` `cell_connect` `cell_disconnect` `net_up` `udisk_install`

> 来源：`p3/app.c` 的 `wem_attrs[]`；`p3/system.c` 的 `sys_attrs[]`。
