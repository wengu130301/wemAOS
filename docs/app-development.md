# wemAOS 应用开发指南

> 从零写一个能在 wemAOS 上跑的 `.wpy` 应用。
>
> - 语言细节见 [`wemthon-syntax.md`](./wemthon-syntax.md)
> - 文件格式与硬限制见 [`wpy-format.md`](./wpy-format.md)
> - 想让 AI 帮你写，见 [`AI-PROMPT.md`](./AI-PROMPT.md)

---

## 一、先跑起来再说

### 1. 拿到 wemVM

wemVM 让你在 macOS / Linux / Windows 上直接跑 wemAOS 应用，不用真机。

```bash
# macOS / Linux
sh src/vm/build.sh          # 产物 src/vm/build/wemvm

# Windows 交叉编译（需要 Zig）
sh src/vm/build_win.sh      # 产物 src/vm/build/wemvm.exe
```

### 2. 写第一个应用

新建 `myapp.wpy`：

```python
# name:我的应用

def on_frame(t):
    wem.clear(0xFF0B0C10)
    wem.text(120, 300, "Hello wemAOS", 48, 0xFFF3EFE4)
```

### 3. 校验并运行

```bash
mkdir -p /tmp/myapps && cp myapp.wpy /tmp/myapps/
cd /tmp/myapps

# 语法校验（等价于真机侧载器的校验，会报错误原文）
src/vm/build/wemvm --apps . --check

# 跑起来并截图
src/vm/build/wemvm --apps . --run myapp --shot shots --fresh
```

截图是 BMP，用系统工具转 PNG 看：`sips -s format png shots/run.bmp --out run.png`（macOS）。

### 4. 驱动输入（脚本化测试）

写一个脚本文件，模拟触摸和按键：

```
launch myapp
wait 400
tap 540 700
wait 500
shot 01_after_tap
key 114
wait 300
shot 02_after_key
state end
```

```bash
src/vm/build/wemvm --apps . --run myapp --frames 800 --script drive.txt --shot shots --fresh
```

脚本指令：

| 指令 | 说明 |
|---|---|
| `launch <id>` | 启动应用 |
| `wait <ms>` | 等待 |
| `tap <x> <y>` | 点击 |
| `down <x> <y>` / `move <x> <y>` / `up <x> <y>` | 按下 / 移动 / 抬起（滑动手势） |
| `key <code>` | 物理按键（`114` = 音量+，`115` = 音量−） |
| `shot <名字>` | 截图到 `--shot` 目录 |
| `state <标签>` | 打印内部状态 |

---

## 二、应用长什么样

一个 `.wpy` 应用 = **一个文件**，结构通常是：

```python
# name:显示名          ← 启动器上显示的名字

# 1. 常量（颜色、布局）
COL_BG = 0xFF0B0C10

# 2. 全局状态（用 dict 存，因为没有 class）
st = {"score": 0, "running": 0}

# 3. 辅助函数
def text_center(cx, y, s, size, color):
    wem.text(cx - wem.text_width(s, size) / 2, y, s, size, color)

# 4. 生命周期钩子
def on_start():
    pass

def on_frame(t):
    # 每帧画界面
    pass

def on_down(x, y):
    # 处理点击
    pass
```

**顶层代码编译后立即执行**（相当于 `main`），之后由钩子驱动。没定义的钩子不会被调用。

---

## 三、画界面

### 屏幕

逻辑分辨率固定 **1080 × 2160**，原点左上。`wem.width` / `wem.height` 可读。

### 颜色

**`0xAARRGGBB` 的整数**，不是元组。系统自带的墨色主题：

```python
COL_BG    = 0xFF0B0C10   # 深墨底
COL_CARD  = 0xFF15171D   # 卡片
COL_BTN   = 0xFF232730   # 按钮
COL_TEXT  = 0xFFF3EFE4   # 暖白文字
COL_DIM   = 0xFF8F8A80   # 次要文字
COL_DIM2  = 0xFF625E58   # 更暗
COL_ACC   = 0xFFE1552A   # 朱砂强调
COL_TEAL  = 0xFF3FB6A8   # 青绿
```

### 绘图原语

```python
wem.clear(color)
wem.rect(x, y, w, h, color)
wem.round_rect(x, y, w, h, r, color)      # 圆角
wem.circle(x, y, r, color)
wem.ring(x, y, r, th, color)              # 圆环
wem.line(x1, y1, x2, y2, th, color)
wem.glow(x, y, r, color, strength)        # 径向光晕
wem.text(x, y, s, size, color)
wem.bigtext(x, y, s, scale, color)        # 点阵放大字
wem.icon("calc", x, y, size, color, opacity)
```

### 文字对齐

`wem.text(x, y, ...)` 的 `x` 是**左边缘**。居中和右对齐要自己算：

```python
def text_center(cx, y, s, size, color):
    wem.text(cx - wem.text_width(s, size) / 2, y, s, size, color)

def text_right(rx, y, s, size, color):
    wem.text(rx - wem.text_width(s, size), y, s, size, color)
```

### 命中测试

```python
def in_rect(x, y, rx, ry, rw, rh):
    if x < rx or x > rx + rw:
        return False
    if y < ry or y > ry + rh:
        return False
    return True

def on_down(x, y):
    if in_rect(x, y, 180, 860, 320, 140):
        # 点到了按钮
        pass
```

---

## 四、存数据

每个应用有独立命名空间，落到底层 wemfs，**掉电不丢**。

```python
wem.file_write("best", "42")
s = wem.file_read("best")      # 文件不存在返回 None
wem.file_list()                # ["best", ...]
wem.file_delete("best")
```

- 你传的只是 `<name>`，系统自动加 `d.<appid>.` 前缀。
- `<name>` 只能含 `[a-z0-9_-]`，且 `2 + len(appid) + 1 + len(name) ≤ 31`。
- 数据区文件总数上限 256。wemfs 是日志式覆盖写，**反复改写同一个文件会泄漏空间**。

### 读回数字要防脏数据

`int()` 遇到非数字会抛错，把应用打进错误页。自己遍历字符算：

```python
def to_int(s):
    if s == None:
        return 0
    v = 0
    i = 0
    while i < len(s):
        c = ord(s[i])
        if c < 48 or c > 57:
            return 0
        v = v * 10 + (c - 48)
        i += 1
    return v
```

---

## 五、五个必踩的坑

### 1. 列表的 `==` 和 `in` 是按引用的

```python
a = [[1, 2]]
b = [[1, 2]]
print(a == b)        # False ！不是按内容比较
print([1, 2] in a)   # False ！
```

**不要用 `[[x, y]]` 存二维坐标**。编码成单个整数：

```python
COLS = 16
def cell(x, y):
    return y * COLS + x

snake = [cell(5, 5), cell(5, 6), cell(5, 7)]
if cell(nx, ny) in snake:      # 这样才对
    ...
```

### 2. 没有随机数

自己写 PRNG（MINSTD Lehmer，峰值约 1e14，i64 安全）：

```python
def rnd(seed):
    return (seed * 48271) % 2147483647

# 用法
st["seed"] = rnd(st["seed"])
v = st["seed"] % 16
```

### 3. 不要依赖 `lib.wpy`

系统应用共用 `src/p3/apps/lib.wpy`（`dget` / `fit` 等），构建时自动拼到系统应用最前面。

**但 U 盘侧载不会拼**，用了就报「未定义的变量」。
→ **要什么函数自己写在文件里。**

wemVM 开发期会自动拼（如果目录里有 `lib.wpy`），所以这个坑在 VM 里测不出来。
**上真机前确认应用不依赖 lib** —— 最简单的办法：把应用单独放一个空目录跑 `--check`。

### 4. 字库只有 ASCII + 常用中文

| 写了 | 屏幕上显示 |
|---|---|
| `"−1"`（U+2212 减号） | `?1` |
| `"×"` `"÷"` `"≈"` `"→"` | `?` |

**算术符号一律用 ASCII**：`-` `*` `/` `=`；箭头写 `->`。

### 5. 别一上来就跑

`on_frame` 每帧都调，800ms 超时。游戏类应用如果开局直接跑，用户来不及反应就撞墙了。

→ **初始状态设为「点击开始」**，等 `on_down` 再启动计时。

---

## 六、装到真机

### U 盘侧载（推荐）

1. 把 `xxx.wpy` 放进 U 盘**根目录**
   - 支持 FAT32 / **exFAT** / ext4；**NTFS 不行**
2. 手机上：设置 → **U盘安装应用** → 扫描安装
3. 破损文件会被编译校验拦下并回显错误原文；不合规文件名直接跳过

**注意**：
- 文件名去掉 `.wpy` 就是应用 id，必须匹配 `[a-z0-9_-]{1,12}`，且不能与 8 个系统应用重名
  （`home` `settings` `clock` `notes` `calc` `files` `browser` `diag`）。
- macOS 会在 FAT/exFAT 盘上生成 `._xxx.wpy` 伴生文件，它也会被扫到，
  但 id 含 `.` 不合规 → 侧载器跳过并打一行 `ud: skip bad name`。**无害**。
- **测 U 盘前把手机充到 20% 以上** —— 低电量时高通 smblib 会禁止 OTG 对外供电，
  硬件保护绕不过去。

### 打进 boot 镜像

放进 `src/p3/apps/`，在 `src/p3/make_sources.py` 的 `APPS` 列表里加 id，然后：

```bash
sh src/p3/build_one.sh p3.14
```

这条路的应用会跟着镜像走，且**会**被拼上 `lib.wpy`。

---

## 七、完整示例：贪吃蛇

仓库 `apps/snake.wpy` 是一个完整可玩的贪吃蛇，覆盖了滑动手势、方向键、音量键、
暂停、最高分持久化。可以直接当参考。

关键实现：

```python
# 格子编码成整数（因为列表 == / in 是按引用的）
COLS = 16
def cell(x, y):
    return y * COLS + x

# 自带 PRNG
def rnd(seed):
    return (seed * 48271) % 2147483647

# 吃食物
if snake[0] == food:
    score += 1
    snake.append(snake[len(snake) - 1])   # 变长
    food = spawn()
```

运行：

```bash
cd apps
../src/vm/build/wemvm --apps . --check
../src/vm/build/wemvm --apps . --run snake --shot shots --fresh
```

---

## 八、常见错误对照

| 错误信息 | 含义 |
|---|---|
| 未定义的变量: xxx | 用了没定义的名字；或依赖了 `lib.wpy` 但没带 |
| 缩进过深 / 缩进不匹配 | 缩进超 62 层，或空格/tab 混用 |
| 常量过多 | 单个 proto 常量表超 2048 |
| 参数过多 | 函数参数超 12，或调用实参超 200 |
| 标识符过长 | 变量/函数名超 64 字符 |
| 文件过大 | 源码超 128 KB |
| 文件名非法 | 数据区文件名含非法字符或超 31 字节 |
| 存储空间不足 | wemfs 数据区写满 |
| 字典中不存在该键 | `d[k]` 缺键，改用 `d.get(k, 默认)` |
| 不支持的类型相加 | 例如 `str + int` |
| 除数不能为 0 | |
| 内存不足（Wemthon 堆已满） | 8MB 堆耗尽 |

完整错误原文表见 [`wemthon-syntax.md`](./wemthon-syntax.md) §十二。

---

## 九、交付前自检

- [ ] 文件名去掉 `.wpy` 后匹配 `[a-z0-9_-]{1,12}`，不与系统应用重名
- [ ] 文件开头有 `# name:显示名`
- [ ] 没有 `import` / `class` / `lambda` / `try` / `del` / `is` / 切片 / 三目 / 解包 / f-string
- [ ] 字符串没用 `.split()` `.find()` `.upper()` 等方法（改用全局函数）
- [ ] 没有依赖 `lib.wpy` —— **单独放空目录跑一次 `--check` 确认**
- [ ] 二维坐标没用 `[[x, y]]` 存（改用整数编码）
- [ ] 没有超 250 字节的单个字符串字面量
- [ ] 算术符号用的是 ASCII，不是 Unicode
- [ ] 源码 < 128 KB
- [ ] 所有 `if` / `for` / `while` / `def` 冒号后都是换行 + 缩进块
