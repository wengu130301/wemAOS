# wemAOS 应用开发 — 给 AI 的完整上下文

> **这份文档是自包含的。** 把它整份贴给 AI，它就能直接写出一个能跑在 wemAOS 上的 `.wpy` 应用。
> 不要让 AI 凭 CPython 的习惯写 —— wemthon 只是 Python 的一个极小子集，**没写到的特性一律不存在**。

---

## 0. 一句话

wemAOS（闻瓷系统）是一个跑在手机上的自研操作系统。应用是**单个 UTF-8 文本文件**，用
**wemthon**（自研的最小 Python 子集字节码虚拟机）写成，扩展名 `.wpy`。

---

## 1. 硬约束：wemthon **没有**什么

这是最容易出错的地方。AI 默认会写的东西，这里大多不存在。

| 想要的 | wemthon 里 |
|---|---|
| `import` / `class` / `lambda` | ❌ 不存在。只有内置函数 + `wem.*` + `sys.*` 两个模块 |
| `try` / `except` / `raise` / `assert` | ❌ 不存在。靠预判和返回值 |
| `del x` / `del a[i]` | ❌ 不存在。列表用 `pop()`，字典用 `pop(k)` |
| `a[1:3]` 切片 | ❌ 不是语法。用全局 `substr(s, 起始, 长度)` |
| `a if b else c` 三目 | ❌ 不存在。写 `if/else` 语句 |
| `x, y = 1, 2` 解包 | ❌ 不存在。写两行 |
| `f"{x}"` f-string | ❌ 不存在。用 `str(x)` + `"+"` 拼接 |
| `**` 幂 / `&` `\|` `^` `<<` 位运算 | ❌ 不存在 |
| `is` / `with` / `yield` / `as` | ❌ 不存在 |
| `s.upper()` `s.strip()` `s.split()` `s.find()` | ❌ 字符串**没有任何方法**。用全局函数 `split(s, sep)` / `find(s, sub)` / `substr(s, i, n)` |
| `d.items()` `d.values()` | ❌ 只有 `d.keys()` + `d[k]` |
| `l.sort()` `l.remove()` `l.index()` `l.extend()` | ❌ 只有 `append` / `pop` / `clear` / `insert` |
| `"x" * 3` | ❌ 不存在。用 `"x" + "x" + "x"` |
| 默认参数 `def f(a=1)` | ❌ 不存在。全部按位置传参 |
| 关键字传参 `f(a=1)` | ❌ 不存在 |
| `*args` / `**kwargs` | ❌ 不存在。参数最多 12 个 |
| 属性赋值 `obj.attr = 1` | ❌ 不存在。用字典当对象 |
| `random` / `math` / `time` / `os` | ❌ 没有标准库。随机数自己写 PRNG，时间用 `sys.*` |
| 多行 `if x: y = 1` | ❌ 冒号后**必须换行 + 缩进块** |
| 元组 / 集合 | ❌ 不存在。只有 list / dict |

### 三个必须记住的语义陷阱

1. **列表和字典的 `==` 与 `in` 是按引用比较的**，不是按内容。
   `[[1,2]] == [[1,2]]` 是 `False`；`[1,2] in [[1,2]]` 也是 `False`。
   → **不要用 `[[x,y]]` 存二维坐标**。把二维位置编码成**单个整数**：`cell = y * COLS + x`，
   这样 `in` / `==` 才对。

2. **`/` 永远得 float**（`5/2 → 2.5`）。要整数用 `//`。

3. **`d["k"]` 缺键直接运行时错误**「字典中不存在该键」。不确定时用 `d.get("k", 默认值)`。

---

## 2. 有的是什么

### 2.1 类型

`int`（i64）· `float`（double）· `str` · `bool` · `None` · `list` · `dict` · `range` · 函数

- 字符串下标/长度按 **UTF-8 码点**计；下标返回**单字符字符串**；支持负下标。
- 标识符只能 ASCII `[A-Za-z_][A-Za-z0-9_]*`，**不能用中文做变量名**。中文只能写在字符串里。
- 真假：`None` / `False` / `0` / `0.0` / `""` / `[]` / `{}` 为假，其余为真。

### 2.2 语句

```python
x = 1
x += 1          # 复合赋值只有 = += -= *= /=（变量和下标都支持）
a[0] = 5
d["k"] = "v"    # 新键可直接写入

if cond:
    ...
elif cond2:
    ...
else:
    ...

while cond:
    ...
    break       # 每层循环最多 32 个 break
    continue

for i in range(10):
    ...
for item in my_list:
    ...
for ch in "你好":      # 逐 UTF-8 字符
    ...
for k in my_dict:      # 遍历键
    ...

def f(a, b):
    return a + b       # 无 return 时末尾自动 return None

def g():
    global counter     # 读/改全局必须声明；顶层本来就是全局
    counter += 1

pass                   # 空块占位
```

- 循环嵌套最深 16 层，函数嵌套最深 12 层。
- `elif` 最多 32 个。
- 函数是值：可以赋给变量、放进列表/字典、当参数传。

### 2.3 运算符优先级（低 → 高）

```
or  <  and  <  not  <  == != < <= > >= in  <  + -  <  * / // %  <  一元 -  <  f(x) a[i] a.b
```

- `+`：数字相加 / **字符串拼字符串** / 列表拼列表。其它组合报「不支持的类型相加」。
- `//`：整数地板除（向 -∞）。`%`：非负余数，符号跟除数。
- `and` / `or` 短路并返回**操作数本身**（不是 bool）。
- `<` `>` 等：数字之间、字符串之间（按字节序）；混型报错。

### 2.4 全局内置函数（共 21 个，这是全部）

| 函数 | 说明 |
|---|---|
| `print(*args)` | 空格分隔输出，**永远末尾换行**（不支持 `end=`） |
| `len(x)` | 字符串按码点数 / 列表长度 / 字典键数 |
| `str(x)` `repr(x)` | 转字符串 |
| `int(x)` `float(x)` `bool(x)` | 类型转换 |
| `abs(x)` | 绝对值 |
| `type(x)` | 返回类型名字符串，如 `"list"` |
| `range(a[, b[, step]])` | step 不能为 0 |
| `ord(s)` `chr(n)` | 单字符 ↔ 码点 |
| `min(...)` `max(...)` | 多参数，或传单个列表/字符串 |
| `list([x])` | 建列表；可从列表/字符串/可迭代物转换 |
| `substr(s, 起始, 长度)` | **3 参**，全局函数，不是方法 |
| `find(s, 子串)` | 返回下标，找不到 `-1` |
| `split(s, 分隔符)` | 返回列表 |

### 2.5 类型方法（只有 list 和 dict 有）

```python
l.append(v)      l.pop([i])      l.clear()      l.insert(i, v)
d.get(k[, 默认])  d.keys()        d.pop(k[, 默认])
```

`str` / `int` / `float` / `bool` **没有任何方法**。

---

## 3. 应用模型

### 3.1 文件

- 单文件、UTF-8（无 BOM）、扩展名 `.wpy`、换行 LF 或 CRLF。
- **文件名去掉 `.wpy` 就是应用 id**，必须匹配 `[a-z0-9_-]{1,12}`（小写字母/数字/下划线/连字符）。
- id **不得与系统应用重名**：`home` `settings` `clock` `notes` `calc` `files` `browser` `diag`。
- 文件开头连续注释里写 `# name:显示名`（最多扫前 400 行，遇到第一行代码即停）。
  显示名的第一个字符会被用作启动器图标字形。找不到就回退成 id。

```python
# name:我的应用
# 这里可以继续写注释

st = {"n": 0}     # 遇到这行就停止扫描 name:
```

### 3.2 生命周期

顶层代码编译后**立即执行**（相当于 `main`），之后由钩子驱动。没定义的钩子不会被调用。

| 钩子 | 签名 | 何时调用 | 超时 |
|---|---|---|---|
| `on_start()` | 无参 | 顶层代码跑完后调用一次 | 500ms |
| `on_frame(t)` | `t` = 启动后毫秒数 | 每帧，**在这里画界面** | 800ms |
| `on_down(x, y)` | 触点按下 | 触摸 | 500ms |
| `on_move(x, y)` | 触点移动 | 触摸 | 500ms |
| `on_up(x, y)` | 触点抬起 | 触摸 | 500ms |
| `on_key(code)` | 按键码 | 物理键（音量等） | 500ms |
| `on_input(text)` | 确认后的文本 | `wem.input()` 弹出输入框并确认后 | 500ms |

**超时按失败处理（应用进错误页）。** 所以 `on_frame` 里不要做重活。

### 3.3 屏幕与颜色

- 逻辑分辨率固定 **1080 × 2160**，原点左上，单位像素。`wem.width` / `wem.height` 可读。
- 颜色是 **0xAARRGGBB 的整数**（不是元组）：

```python
COL_BG   = 0xFF0B0C10   # 不透明深墨
COL_TEXT = 0xFFF3EFE4   # 不透明暖白
COL_ACC  = 0xFFE1552A   # 不透明朱砂
COL_DIM  = 0xFF8F8A80
```

也可用 `wem.rgb(r, g, b)` / `wem.rgba(r, g, b, a)` 生成。

### 3.4 持久化数据

每个应用有独立命名空间，落到底层 wemfs，掉电不丢。

```python
wem.file_write("notes", "第一条")   # 实际存 d.<appid>.notes
s = wem.file_read("notes")          # 文件不存在返回 None
wem.file_list()                     # ["notes", ...]，前缀已剥掉
wem.file_delete("notes")
```

- `<name>` 只能含 `[a-z0-9_-]`；`2 + len(appid) + 1 + len(name) ≤ 31`，超了读写直接失败。
- 数据区文件总数上限 256。wemfs 是日志式覆盖写，**反复改写同一文件会泄漏空间**。

---

## 4. `wem.*` API（全部）

### 绘图

| 调用 | 参数 | 说明 |
|---|---|---|
| `wem.clear(color)` | 1 | 整屏清色 |
| `wem.rect(x, y, w, h, color)` | 5 | 实心矩形 |
| `wem.round_rect(x, y, w, h, r, color)` | 6 | 圆角矩形（xywh 可为浮点） |
| `wem.circle(x, y, r, color)` | 4 | 实心圆 |
| `wem.ring(x, y, r, th, color)` | 5 | 圆环，`th` 线宽 |
| `wem.line(x1, y1, x2, y2, th, color)` | 6 | 线段 |
| `wem.glow(x, y, r, color, strength)` | 5 | 径向光晕，strength 默认 0.45 |
| `wem.text(x, y, s, size, color)` | 5 | 文字，size 默认 16 |
| `wem.bigtext(x, y, s, scale, color)` | 5 | 点阵放大字，scale 默认 3 |
| `wem.text_width(s, size)` | 2 | 文字宽度（做居中/右对齐用） |
| `wem.big_width(s, scale)` | 2 | 放大字宽度 |
| `wem.icon(id, x, y, size[, color[, opacity]])` | 4~6 | 内嵌图标，**id 找不到返回 False** |
| `wem.logo(x, y, w[, color[, opacity]])` | 3~5 | 开机 logo 图，`w` 为宽度 |

颜色缺省 `0xFF000000`，文字缺省 `0xFFF3EFE4`。

### 数学 / 交互 / 文件

```python
wem.sin(x)   wem.cos(x)              # 弧度
wem.rgb(r, g, b)   wem.rgba(r, g, b, a)
wem.log(s)                            # 写调试日志（进 logdump）
wem.toast(s)                          # 底部提示条
wem.quit()                            # 退出当前应用
wem.input(title, 初始文本)             # 弹系统输入框，确认后回调 on_input(text)
wem.file_read(name)  wem.file_write(name, data)
wem.file_delete(name)  wem.file_list()
wem.width   wem.height                # 常量 1080 / 2160
```

### `wem.icon` 可用的 id（共 9 个）

`settings` `clock` `notes` `calc` `files` `demo` `diag` `hello` `browser`

用其它 id 会返回 `False`（不会报错），可以据此回退到画字形。

---

## 5. `sys.*` API（全部）

```python
# 时间
sys.clock()        # "HH:MM"
sys.clock_sec()    # "HH:MM:SS"
sys.date()         # "YYYY-MM-DD"
sys.date_cn()      # 中文日期串
sys.weekday()      # 星期几
sys.now_ms()       # 毫秒时间戳
sys.epoch()        # Unix 秒

# 电量与设置
sys.battery()      # 电量百分比 int
sys.charging()     # 1=充电中 0=否
sys.brightness()   sys.set_brightness(v)     # 1–100
sys.get(key)       sys.set(key, v)           # key: "brightness" / "fmt24"

# 存储与应用
sys.storage()      # dict: ok/persist/fresh/files/total_mb/used_mb/free_mb
sys.list_apps()    # list[dict]: id/name/glyph/color/user
sys.launch(id)     sys.uninstall(id)
sys.fs_list()      sys.fs_read(name)   sys.fs_delete(name)

# 其它
sys.toast(s)
sys.version()      # "wemAOS P3.14"
sys.udisk_install()   # 触发 U 盘侧载扫描
```

> 网络 API（`sys.web_get` / `sys.net_status` / `sys.ntp_sync` / `sys.wifi_*` / `sys.cell_*` / `sys.net_up`）
> 仍然存在但系统界面已隐藏，**新应用请勿主动暴露网络入口**。

---

## 6. 资源硬限制

| 限制 | 数值 | 后果 |
|---|---|---|
| 单个 `.wpy` 源码 | **128 KB** | 「文件过大」 |
| 单个字符串字面量 | **250 字节** | **静默截断**（长文本用 `+` 拼） |
| 每个 proto 常量表 | 2048 | 「常量过多」 |
| 函数参数 | 12 | 「参数过多」 |
| 调用实参 | 200 | 「参数过多」 |
| 局部变量 / 函数 | 64 | |
| 函数嵌套 | 12 | 「函数嵌套过深」 |
| 循环嵌套 | 16 | 「循环嵌套过深」 |
| `if/elif` 链 | 32 | 「elif 过多」 |
| 每循环 `break` | 32 | |
| `global` 声明 / 函数 | 24 | |
| 标识符长度 | 64 | 「标识符过长」 |
| 缩进栈 | 62 层 | 「缩进过深」 |
| 列表元素 | 65000 | |
| 字典键值对 | 32000 | |
| 栈深 / 调用帧 | 256 / 48 | |
| GC 根数组 | 128 | 运行期保护 |
| 堆 | 8 MB 对象堆 + 4 MB arena | 「内存不足」 |

---

## 7. 实战要点（踩过的坑）

### 7.1 不要依赖 `lib.wpy`

系统应用共用 `p3/apps/lib.wpy`（`dget` / `fit` 等），构建时会被自动拼到系统应用最前面。
**但 U 盘侧载不会拼** —— 用了就会报「未定义的变量」。
→ **要什么函数就自己写在文件里。**

### 7.2 没有随机数

自己写 PRNG。MINSTD Lehmer 足够（峰值约 1e14，i64 安全）：

```python
def rnd(seed):
    return (seed * 48271) % 2147483647
# 用法：st["seed"] = rnd(st["seed"])  →  1..2147483646
```

### 7.3 读回数字不要依赖 `int()` 容错

脏数据会把应用打进错误页。自己遍历字符算：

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

### 7.4 界面别一上来就跑

`on_frame` 每帧都调，220ms 一步的游戏用户来不及反应就撞墙了。
→ **初始状态设为「点击开始」**，等 `on_down` 再启动计时。

### 7.5 居中 / 右对齐文字

```python
def text_center(cx, y, s, size, color):
    w = wem.text_width(s, size)
    wem.text(cx - w / 2, y, s, size, color)

def text_right(rx, y, s, size, color):
    w = wem.text_width(s, size)
    wem.text(rx - w, y, s, size, color)
```

### 7.6 字库只有 ASCII + 常用中文

点阵字库**没有**全角标点和特殊符号。实测踩过的：

| 写了 | 屏幕上显示 |
|---|---|
| `"−1"`（U+2212 减号） | `?1` |
| `"×"` `"÷"` `"≈"` `"→"` | `?` |

→ **算术符号一律用 ASCII**（`-` `*` `/` `=`），箭头用 `->`，不要用 Unicode 符号。

### 7.7 常用布局常量

```python
W = 1080
H = 2160
SAFE_TOP = 120        # 顶部状态栏之下
```

---

## 8. 完整可运行示例（可直接当模板）

```python
# name:计数器

COL_BG    = 0xFF0B0C10
COL_CARD  = 0xFF15171D
COL_BTN   = 0xFF232730
COL_TEXT  = 0xFFF3EFE4
COL_DIM   = 0xFF8F8A80
COL_ACC   = 0xFFE1552A

st = {"n": 0, "last": ""}

def text_center(cx, y, s, size, color):
    wem.text(cx - wem.text_width(s, size) / 2, y, s, size, color)

def in_rect(x, y, rx, ry, rw, rh):
    if x < rx or x > rx + rw:
        return False
    if y < ry or y > ry + rh:
        return False
    return True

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

def on_start():
    saved = wem.file_read("count")
    if saved != None:
        st["n"] = to_int(saved)

def save():
    wem.file_write("count", str(st["n"]))

def on_frame(t):
    wem.clear(COL_BG)

    wem.text(96, 150, "计数器", 48, COL_TEXT)
    wem.text(96, 220, sys.version(), 20, COL_DIM)

    wem.round_rect(60, 340, 960, 420, 48, COL_CARD)
    text_center(540, 460, str(st["n"]), 120, COL_ACC)
    text_center(540, 640, "电量 " + str(sys.battery()) + "%  ·  " + sys.clock_sec(), 24, COL_DIM)

    wem.round_rect(180, 860, 320, 140, 40, COL_BTN)
    text_center(340, 905, "-1", 48, COL_TEXT)

    wem.round_rect(580, 860, 320, 140, 40, COL_BTN)
    text_center(740, 905, "+1", 48, COL_TEXT)

    wem.round_rect(180, 1060, 720, 140, 40, COL_BTN)
    text_center(540, 1105, "归零", 40, COL_TEXT)

    wem.text(96, 1300, "上次输入：" + st["last"], 24, COL_DIM)
    wem.text(96, 1980, "音量+ / 音量- 也能加减", 20, COL_DIM)

def on_down(x, y):
    if in_rect(x, y, 180, 860, 320, 140):
        st["n"] -= 1
        save()
    elif in_rect(x, y, 580, 860, 320, 140):
        st["n"] += 1
        save()
    elif in_rect(x, y, 180, 1060, 720, 140):
        st["n"] = 0
        save()
        sys.toast("已归零")

def on_key(code):
    if code == 114:        # 音量+
        st["n"] += 1
        save()
    elif code == 115:      # 音量−
        st["n"] -= 1
        save()

def on_input(text):
    st["last"] = text
```

---

## 9. 交付前自检清单

让 AI 写完后逐条核对：

- [ ] 文件名去掉 `.wpy` 后匹配 `[a-z0-9_-]{1,12}`，且不与 8 个系统应用重名
- [ ] 文件开头有 `# name:显示名`
- [ ] **没有** `import` / `class` / `lambda` / `try` / `del` / `is` / 切片 / 三目 / 解包 / f-string / `**`
- [ ] 字符串**没有**用 `.split()` `.find()` `.upper()` `.strip()` 等方法（改用全局函数）
- [ ] 没有 `random` / `math` / `time` / `os`
- [ ] 没有依赖 `lib.wpy` 里的函数（`dget` / `fit` 等）
- [ ] 二维坐标**没有**用 `[[x, y]]` 存（改用整数编码）
- [ ] 字典取值用了 `.get()` 或确定键存在
- [ ] 没有超 250 字节的单个字符串字面量
- [ ] `on_frame` 里没有重活（800ms 超时）
- [ ] 颜色是 `0xAARRGGBB` 整数，不是元组
- [ ] 源码总大小 < 128 KB
- [ ] 所有 `if` / `for` / `while` / `def` 冒号后都是**换行 + 缩进块**

---

## 10. 装到真机

1. 把 `xxx.wpy` 放进 U 盘**根目录**（FAT32 / exFAT / ext4 都行，NTFS 不行）
2. 手机上：设置 → **U盘安装应用** → 扫描安装
3. 破损文件会被编译校验拦下并回显错误原文；不合规文件名直接跳过

开发期用 wemVM 在电脑上跑（见 [`app-development.md`](./app-development.md)）。
