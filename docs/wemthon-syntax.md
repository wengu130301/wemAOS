# wemthon 语法参考

> 本文全部内容抠自解释器源码 `p2/interp/`（`wemthon.h` / `wm_compile.c` / `wm_core.c`）与真实应用 `p3/apps/*.wpy`，以及宿主 API `p3/app.c`（`wem.*`）和 `p3/system.c`（`sys.*`）。
> 结论先行：**wemthon 是自研的最小 Python 子集字节码虚拟机**——语法长得像 Python，但只有本文写到的这些。没有的特性就是没有，不要按 CPython 习惯写。

---

## 一、语言定位

| 项 | 事实 |
|---|---|
| 实现 | 纯 C、无 libc 依赖的字节码 VM（编译器单遍编译到自定义 opcode） |
| 源码形态 | `.wpy` 单文件脚本（UTF-8） |
| 执行方式 | **运行时编译**（`wm_vm_compile` 把源码编成字节码立即执行，不是构建期预编译） |
| 编译返回值 | **`1` = 成功，`0` = 失败**（`vm->errbuf` 带错误信息；`wemthon.h` 旧注释曾写反，以实现为准） |
| 字符串编码 | 内部按字节存，索引/长度按 **UTF-8 码点** 计 |
| 堆 | 8MB 对象堆 + 4MB arena；GC 为标记清除（`WM_GRAY_MAX` 灰色集） |

---

## 二、词法

### 1. 注释与编码
- `#` 到行尾为注释。
- 文件顶部连续注释/空行里的 `# name:显示名` 会被系统解析为**应用显示名**（见 §七）。
- 源码是 UTF-8；标识符只能是 ASCII（`[A-Za-z_][A-Za-z0-9_]*`），**不能用中文做变量名**。中文只能出现在字符串里。

### 2. 缩进（块结构）
- 用缩进分块，**必须换行后缩进**（冒号后不能同一行写语句）。
- 空格缩进；tab 记作 4 栏。缩进栈最深 62 层，超了报「缩进过深」。
- 括号 `()[]{}` 内的换行不算语句换行（可自由折行）。
- 行尾 `\` 续行可用。

### 3. 字面量

| 类型 | 写法 | 说明 |
|---|---|---|
| 整数 | `123`、`0xFF`（十六进制） | i64；十进制读到约 9e18 截断保护 |
| 浮点 | `1.5`、`1e10`、`2.5e-3` | double；`e` 指数夹在 ±300 |
| 字符串 | `'...'`、`"..."`、`'''...'''`、`"""..."""` | 三引号可跨行；单行字符串未闭合报错 |
| 布尔 | `True` / `False` | 独立类型（`WM_V_BOOL`） |
| 空 | `None` | |
| 列表 | `[1, 2, 3]`、`[]` | 元素上限 65000 |
| 字典 | `{"a": 1, "b": 2}`、`{}` | 键值对上限 32000 |

**字符串转义**（只认这些）：

| 转义 | 含义 |
|---|---|
| `\n` `\t` `\r` `\0` | 换行 / 制表 / 回车 / 空字符 |
| `\\` `\'` `\"` | 反斜杠 / 单引号 / 双引号 |
| `\` + 换行 | 续行（吃掉换行） |
| 其它 `\x` | **原样保留反斜杠后的字符**（没有 `\u`、`\xNN`、f-string） |

单个字符串字面量的 token 缓冲上限 **250 字节**（`WM_STRTOK_MAX`），超长字符串请用 `+` 拼接。

### 4. 关键字（完整表）
```
and  or  not  in  True  False  None
if  elif  else  while  for  break  continue  pass
def  return  global
```
**没有**：`import` / `class` / `lambda` / `try` / `except` / `finally` / `with` / `as` / `assert` / `yield` / `raise` / `del` / `is` / `f""` 前缀 / 切片冒号。

---

## 三、类型系统

| 类型 | `type()` 返回 | 可下标 | 可 for 遍历 | 可 `in` |
|---|---|---|---|---|
| `bool` | `"bool"` | — | — | — |
| `int` | `"int"` | — | — | — |
| `float` | `"float"` | — | — | — |
| `str` | `"str"` | ✅ 按 UTF-8 码点，支持负下标 | ✅ 逐字符 | ✅ 子串判断 |
| `list` | `"list"` | ✅ 支持负下标 | ✅ | ✅ 元素相等 |
| `dict` | `"dict"` | ✅ 键取值，**缺键报错** | ✅ 遍历键 | ✅ 键存在 |
| `range` | `"range"` | — | ✅ | — |
| 函数 / 内建 / 模块 | — | — | — | — |

要点：
- **没有元组、集合、切片**。`a[1:3]` 不是语法。
- 字典取值 `d["k"]` 缺键直接运行时错误「字典中不存在该键」；安全取用 `d.get("k", 默认值)`。
- 字符串下标返回**单字符字符串**（不是整数）。
- 真假判定：`None`/`False`/`0`/`0.0`/空串/空列表/空字典 为假，其余为真（`bool()` 同此规则）。

---

## 四、运算符

### 优先级（低 → 高）
```
or
and
not
==  !=  <  <=  >  >=  in
+  -
*  /  //  %
一元 -
后缀: f(x)   a[i]   a.b
字面量 / 名字 / (expr) / [list] / {dict}
```

### 语义细则
| 运算 | 规则 |
|---|---|
| `+` | 数字相加；**字符串拼接字符串**；**列表拼接列表**。其它组合报「不支持的类型相加」 |
| `-` `*` | 仅数字。`str * n` **不支持**（没有重复拼接） |
| `/` | **永远得 float**（`5/2 → 2.5`）；除 0 报错 |
| `//` | 整数地板除（向 -∞ 取整）；两边都是整数得 int，否则 float 地板 |
| `%` | 与 Python 一致的**非负余数**（符号跟除数） |
| `==` `!=` | 数字按值；字符串按字节；列表/字典按引用语义（不是深比较） |
| `<` `<=` `>` `>=` | 数字之间、字符串之间（按字节序）；混型报错 |
| `in` | `x in 列表`（元素相等）/ `x in 字典`（键存在）/ `子串 in 字符串` |
| `and` `or` `not` | 短路求值，返回**操作数本身**（不是强制 bool），与 Python 一致 |
| 一元 `-` | 仅数字 |

**没有**：`**` 幂、位运算（`& | ^ << ~`）、三元 `a if b else c`、海象 `:=`、解包赋值 `a, b = 1, 2`、增强赋值 `//= ` `%=`。

复合赋值只有：`=` `+=` `-=` `*=` `/=`（变量和下标都支持：`x += 1`、`a[i] += v`）。

---

## 五、语句

### 1. 赋值
```python
x = 1
x += 1
a[0] = 5
a[i] += 2
d["k"] = "v"      # 键已存在则覆盖；新键也可直接写入（SET_INDEX 支持新增）
```
- 只有**单名字赋值**和**单层/多层下标赋值** `a[i][j] = v`。
- **没有**多目标赋值、属性赋值（`obj.attr = 1` 不可）、`global` 之外的作用域声明。

### 2. if / elif / else
```python
if x > 0:
    y = 1
elif x == 0:
    y = 0
else:
    y = -1
```
- 冒号后**必须换行 + 缩进块**。`if x: y = 1` 单行写法**不行**。
- `elif` 最多 32 个。
- 空块写 `pass`。

### 3. while
```python
while i < 10:
    i += 1
    if i == 5:
        continue
    if i == 8:
        break
```

### 4. for … in
```python
for i in range(10):
    ...
for item in my_list:
    ...
for ch in "你好":        # 逐 UTF-8 字符
    ...
for k in my_dict:        # 遍历键
    ...
```
- 只有 `for 名字 in 表达式:` 一种形式；**没有** `for a, b in ...`、`for i := range`。
- `range(n)` / `range(a, b)` / `range(a, b, step)`，step 不能为 0。

### 5. break / continue / pass
- `break` 只能在循环内（最内层生效），每层循环最多 32 个 break。
- 循环嵌套最深 16 层。

### 6. 函数 def / return / global
```python
def add(a, b):
    return a + b

def just_do():
    pass          # 末尾自动 return None

def use_global():
    global counter
    counter += 1
```
- 参数上限 **12** 个；无默认值、无 `*args/**kwargs`、无关键字传参（调用时全部按位置）。
- 函数嵌套 def 最深 12 层；没有闭包捕获（内层函数只能看自己的局部 + `global` 声明的全局）。
- 函数是值，可以赋给变量、放进列表/字典、当参数传。
- 模块层的 `global` 是空操作（顶层本来就是全局）。

### 7. 表达式语句
```python
print("hi")
my_list.append(1)
wem.clear(0xFF000000)
```

---

## 六、内置函数（全局，共 21 个）

| 函数 | 签名 | 说明 |
|---|---|---|
| `print(*args)` | 任意个 | 空格分隔输出，末尾换行（走应用 stdout/日志） |
| `len(x)` | 1 参 | 字符串按码点数、列表长度、字典键数 |
| `str(x)` | 1 参 | 转字符串 |
| `repr(x)` | 1 参 | 转表示字符串 |
| `int(x)` | 1 参 | 整数；可从数字/字符串解析；不能转 nan |
| `float(x)` | 1 参 | 浮点 |
| `bool(x)` | 1 参 | 布尔 |
| `abs(x)` | 1 参 | 绝对值 |
| `range(a[, b[, step]])` | 1~3 参 | 生成 range 对象 |
| `type(x)` | 1 参 | 返回类型名字符串 |
| `ord(s)` | 1 参 | 单字符 → 码点 |
| `chr(n)` | 1 参 | 码点 → 单字符 |
| `min(...)` / `max(...)` | ≥1 参 | 多参数比较，或单个列表/字符串 |
| `list([x])` | 0~1 参 | 建列表；可从列表/字符串（逐字符）/可迭代物转换 |
| `substr(s, 起始, 长度)` | **3 参** | 字符串切取（**全局函数**，不是方法） |
| `find(s, 子串)` | 2 参 | 返回下标，找不到返回 -1 |
| `split(s, 分隔符)` | 2 参 | 返回列表 |

**注意**：字符串没有 `.split()` / `.find()` 方法——用全局 `split()` / `find()` / `substr()`。这是和 CPython 差异最大的地方之一。

---

## 七、类型方法（只有 list 和 dict 有）

### list 方法
| 方法 | 说明 |
|---|---|
| `l.append(v)` | 追加 |
| `l.pop([i])` | 默认弹末尾；可给下标（支持负）；空列表报错 |
| `l.clear()` | 清空 |
| `l.insert(i, v)` | 插入到下标 i（越界自动夹到 [0, len]） |

### dict 方法
| 方法 | 说明 |
|---|---|
| `d.get(k[, 默认])` | 安全取值，缺键返回默认或 `None` |
| `d.keys()` | 返回键列表 |
| `d.pop(k[, 默认])` | 删键返回值；无默认且缺键报错 |

**str、int、float、bool 没有任何方法。** `s.upper()`、`s.strip()`、`d.items()`、`l.sort()` 全都不存在。要排序自己写，要拼接用 `+`。

---

## 八、`.wpy` 应用模型

### 1. 文件约定
- 单文件、UTF-8、扩展名 `.wpy`。
- 头部注释里可写显示名：
  ```python
  # name:我的应用
  # 更多说明……
  ```
  系统只扫描**开头连续注释/空行**里的 `name:`（最多前 400 行），遇到正文代码即停止。
- 用户应用文件名规则：`u.<id>.wpy` 放进 wemfs 数据区（U 盘侧载安装器会自动处理）；id 必须匹配 `[a-z0-9_-]{1,12}`，且不得与系统应用重名。

### 2. 生命周期钩子（可选，按需定义）
| 钩子 | 签名 | 何时调用 |
|---|---|---|
| `on_start()` | 无参 | 源码顶层执行完后调用一次 |
| `on_frame(t)` | `t` = 启动后毫秒数 | 每帧（驱动重绘） |
| `on_down(x, y)` | 触点按下 | 触摸事件 |
| `on_move(x, y)` | 触点移动 | |
| `on_up(x, y)` | 触点抬起 | |
| `on_key(code)` | 按键码 | 物理键（音量等） |
| `on_input(text)` | 键盘确认后的文本 | `wem.input()` 弹出输入框并确认后 |

顶层代码在编译后立即执行（相当于 `main`）；之后由 `on_frame` 驱动画面。没有定义的钩子不会被调用。

### 3. 屏幕与颜色
- 逻辑分辨率 **1080 × 2160**（`wem.width` / `wem.height`）。
- 颜色是 **0xAARRGGBB** 整数（不是元组）。常用：
  ```python
  COL_BG   = 0xFF0B0C10
  COL_TEXT = 0xFFF3EFE4
  COL_ACC  = 0xFFE1552A
  ```
  也可用 `wem.rgb(r, g, b)` / `wem.rgba(r, g, b, a)` 生成。

### 4. 应用数据
- 每个应用有独立数据命名空间（用户应用为 `d.<id>.*`）。
- 持久读写走 `wem.file_write` / `wem.file_read` / `wem.file_list` / `wem.file_delete`（底层 wemfs，掉电不丢）。

---

## 九、`wem.*` 绘图与交互 API

> 定义在 `p3/app.c` 的 `wem_module`。坐标原点左上，单位像素。

### 绘图
| 调用 | 参数 | 说明 |
|---|---|---|
| `wem.clear(color)` | 1 | 整屏清色 |
| `wem.rect(x, y, w, h, color)` | 5 | 实心矩形 |
| `wem.round_rect(x, y, w, h, r, color)` | 6 | 圆角矩形（xywh 可为浮点） |
| `wem.circle(x, y, r, color)` | 4 | 实心圆 |
| `wem.ring(x, y, r, th, color)` | 5 | 圆环（th 线宽） |
| `wem.line(x1, y1, x2, y2, th, color)` | 6 | 线段 |
| `wem.glow(x, y, r, color, strength)` | 5 | 径向光晕，strength 默认 0.45 |
| `wem.text(x, y, s, size, color)` | 5 | 文字（size 默认 16） |
| `wem.bigtext(x, y, s, scale, color)` | 5 | 点阵放大字（scale 默认 3） |
| `wem.text_width(s, size)` | 2 | 文字宽度 |
| `wem.big_width(s, scale)` | 2 | 放大字宽度 |
| `wem.icon(id, x, y, size[, color[, opacity]])` | 4~6 | 画内嵌图标；**id 找不到返回 False**（可回退字形） |
| `wem.logo(x, y, w[, color[, opacity]])` | 3~5 | 开机 logo 图，w 为宽度，高度按比例 |

颜色参数缺省 `0xFF000000`；文字缺省 `0xFFF3EFE4`。

### 数学
| 调用 | 说明 |
|---|---|
| `wem.sin(x)` / `wem.cos(x)` | 弧度；自研近似实现 |
| `wem.rgb(r, g, b)` | → 0xFFRRGGBB |
| `wem.rgba(r, g, b, a)` | → 0xAARRGGBB |

### 系统交互
| 调用 | 说明 |
|---|---|
| `wem.quit()` | 退出当前应用 |
| `wem.input(title, 初始文本)` | 弹系统输入框；确认后回调 `on_input(text)` |
| `wem.toast(s)` | 底部提示条 |
| `wem.log(s)` | 写调试日志（进 logdump） |
| `wem.file_read(name)` / `file_write(name, data)` / `file_delete(name)` / `file_list()` | 应用私有持久文件 |
| `wem.width` / `wem.height` | 常量属性：1080 / 2160 |

---

## 十、`sys.*` 系统 API

> 定义在 `p3/system.c` 的 `g_sys_module`。**网络相关 API 仍保留但界面已全部隐藏**——侧载应用请勿主动暴露网络入口。

### 时间
| 调用 | 返回 |
|---|---|
| `sys.clock()` | `"HH:MM"` |
| `sys.clock_sec()` | `"HH:MM:SS"` |
| `sys.date()` | `"YYYY-MM-DD"` |
| `sys.date_cn()` | 中文日期串 |
| `sys.weekday()` | 星期几 |
| `sys.now_ms()` | 毫秒时间戳 |
| `sys.epoch()` | Unix 秒 |

### 电量与设置
| 调用 | 说明 |
|---|---|
| `sys.battery()` | 电量百分比 int |
| `sys.charging()` | 1=充电中 0=否 |
| `sys.brightness()` / `sys.set_brightness(v)` | 亮度 1–100 |
| `sys.get(key)` / `sys.set(key, v)` | 键：`"brightness"`、`"fmt24"` |

### 存储与应用
| 调用 | 返回 |
|---|---|
| `sys.storage()` | dict：`ok/persist/fresh/files/total_mb/used_mb/free_mb` |
| `sys.list_apps()` | list[dict]：`id/name/glyph/color/user` |
| `sys.launch(id)` | 启动应用 |
| `sys.uninstall(id)` | 卸载用户应用 |
| `sys.fs_list()` / `sys.fs_read(name)` / `sys.fs_delete(name)` | 文件管理 |
| `sys.toast(s)` | 提示条 |
| `sys.version()` | 版本串，形如 `"wemAOS P3.14"` |
| `sys.udisk_install()` | U 盘侧载安装（见交接文档 §九） |

### 网络（后台保留，界面已隐藏）
| 调用 | 说明 |
|---|---|
| `sys.web_get(url)` | HTTP/HTTPS 抓取 |
| `sys.net_status()` | dict：`net_ok/iface/ip/err/ntp_ok/server/src` |
| `sys.ntp_sync()` | 联网对时 |
| `sys.wifi_scan()` / `wifi_connect(ssid, pass)` / `wifi_disconnect()` / `wifi_status()` | Wi-Fi |
| `sys.cell_status()` / `cell_connect()` / `cell_disconnect()` | 蜂窝 |
| `sys.net_up()` | 触发联网 bring-up |

---

## 十一、资源限制（超了直接编译/运行失败）

| 限制 | 数值 | 错误信息 |
|---|---|---|
| 每个 proto 常量表 | **2048** | 「常量过多」 |
| GC 根数组 | **128** | 运行期保护（P3.9 的 KeyError 故障源之一） |
| 局部变量 / 每函数 | 64 | |
| 函数参数 | 12 | 「参数过多」 |
| 调用实参 | 200 | 「参数过多」 |
| 函数嵌套 | 12 | 「函数嵌套过深」 |
| 循环嵌套 | 16 | 「循环嵌套过深」 |
| 每循环 break 数 | 32 | |
| `if/elif` 链 | 32 | 「elif 过多」 |
| `global` 声明/函数 | 24 | |
| 标识符长度 | 64 | 「标识符过长」 |
| 单 token 字符串 | 250 字节 | 静默截断 |
| 函数名记录 | 23 字符 | 截断存储 |
| 栈深 | 256 | |
| 调用帧 | 48 | |
| 调用超时 | on_frame 800ms / 事件 500ms | 超时算失败 |

**侧载校验器就是 `wm_vm_compile` 本身**（在 fork 子进程里跑）：语法错误、常量过多、缩进不匹配等都会在安装时被拦下并回显错误原文。

---

## 十二、常见编译/运行错误原文

方便对照排查：

| 错误信息 | 含义 |
|---|---|
| `此处需要表达式` | 语法残缺（如 `=` 后没值） |
| `缺少 ')'` / `缺少 ']'` / `缺少 '}'` | 括号不闭合 |
| `字典需要 ':'` | `{a, b}` 写成了元组式 |
| `if 后需要 ':'` / `for 后需要 ':'` | 冒号漏写 |
| `此处需要换行（冒号后必须换行缩进块）` | 写了单行 if/def |
| `此处需要缩进代码块` | 冒号后空块且无 `pass` |
| `缩进不匹配` / `缩进过深` | 缩进层级错乱 |
| `行尾有多余内容` | 语句后多了垃圾字符 |
| `break 只能在循环中使用` | break 位置错 |
| `for 后需要循环变量名` / `for 循环缺少 'in'` | for 形态错 |
| `def 后需要函数名` / `参数需要变量名` / `函数定义缺少 ':'` | def 形态错 |
| `常量过多` | 字面量超过 2048 |
| `不支持的类型相加` | 例如 `str + int` |
| `需要数字类型` | 算术混入非数字 |
| `字典中不存在该键` | `d[k]` 缺键（改用 `d.get(k)`） |
| `列表下标越界` / `字符串下标越界` | 索引超出 |
| `该类型不支持下标取值` / `该类型不可迭代` | 类型用错 |
| `除数不能为 0` | |
| `内存不足（Wemthon 堆已满）` | 8MB 堆耗尽 |
| `程序过大（编译区已满）` | 源码/字节码体积超限 |

---

## 十三、与 CPython 的差异速查

| 你可能习惯的写法 | wemthon 里 |
|---|---|
| `s.split(",")` | `split(s, ",")` |
| `s.find("x")` | `find(s, "x")` |
| `s[1:3]` | `substr(s, 1, 2)` |
| `s.upper()` / `s.strip()` | **不存在**，自己写循环 |
| `d.items()` | `d.keys()` + 取值 |
| `l.sort()` | **不存在** |
| `"x" * 3` | **不存在**，用 `"x" + "x" + "x"` |
| `import math` | **不存在**，只有 `wem.*` / `sys.*` |
| `class Foo:` | **不存在**，用 dict 模拟状态 |
| `lambda x: x` | **不存在**，用 `def` |
| `try/except` | **不存在**，靠返回值/预判 |
| `a if b else c` | `if/else` 语句 |
| `x, y = 1, 2` | 两行赋值 |
| `f"{x}"` | `str(x)` 拼接 |
| `print(x, end="")` | `print(x)` 永远换行；用 `wem.log` 或自己拼 |
| `def f(a=1)` | **不存在**默认参数 |
| `obj.attr = 1` | **不存在**属性赋值 |

---

## 十四、最小可运行示例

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
    b = sys.battery()
    wem.text(120, 520, "电量 " + str(b) + "%", 16, 0xFF8F8A80)

def on_down(x, y):
    if in_rect(x, y, 120, 600, 400, 120):
        sys.toast("点到了")
        wem.log("tap at " + str(x) + "," + str(y))

def on_input(text):
    st["last"] = text
```

安装方式（二选一）：
1. **打进 boot 镜像**：放进 `p3/apps/`，走 `make_sources → make_init → rebuild.sh`。
2. **U 盘侧载**：文件命名 `myapp.wpy` 放 U 盘根目录，设置 → U盘安装应用 → 扫描安装。破损文件会被 `wm_vm_compile` 拒装并报错误原文。

---

## 十五、源码索引（要改语言本身时看这里）

| 想改什么 | 看哪里 |
|---|---|
| 关键字 / 词法 | `p2/interp/wm_compile.c` 的 `kw_lookup` / `lex_next` |
| 文法与优先级 | `wm_compile.c` 的 `expr_*` / `stmt_*` |
| 运行时语义 | `p2/interp/wm_core.c` 的 `case OP_*` |
| 内置函数 | `wm_core.c` 的 `wm_b_*` 与 `wm_register_global_builtin` |
| list/dict 方法 | `wm_core.c` 的 `wm_methods_list` / `wm_methods_dict` |
| 常量上限 2048 | `wm_compile.c` 的 `pr->const_cap = 2048` |
| 堆/栈/根上限 | `p2/interp/wemthon.h` 顶部宏 |
| `wem.*` | `p3/app.c` 的 `wem_attrs[]` |
| `sys.*` | `p3/system.c` 的 `sys_attrs[]` |
| 钩子分发 | `p3/app.c` 的 `app_load` / `app_event` / `app_event_text` |
| 应用显示名解析 | `p3/system.c` 的 `sh_name_from_src` |
| 侧载校验 | `p3/udisk.h` 的 `ud_val_worker`（fork + `wm_vm_compile`） |
