# wemAOS（闻瓷系统）

一个跑在 **Xiaomi Mi MIX 2S（polaris）** 上的自研操作系统。

不依赖 Android、不依赖 libc —— 从 initramfs 里的 `/init` 开始，全部自己写：
DRM 显示、触摸输入、块设备文件系统、脚本语言虚拟机、图形栈、8 个系统应用。

**当前版本：P3.14**

---

## ⚠️ 先说清楚：这个项目大量使用了 AI 辅助

**本项目的大部分代码是在 AI 辅助下写出来的。**

这不是什么藏着掖着的事，直接摊开讲：

- 架构设计、代码实现、调试排查、文档撰写，都有 AI 参与
- 代码里有不少「AI 味」的东西：注释偏解释性、命名偏直白、有些地方过度防御
- 我们做了验证：设备端静态编译通过且**未定义符号为 0**、主机端全量回归 **PASS**、
  刷机包完整性校验通过 —— 但**真机行为仍有大量未验证的部分**

**如果你不接受 AI 辅助的代码，这个项目不适合你，请直接关掉。**

**如果你觉得「AI 写的代码不配叫项目」—— 不喜勿喷，仓库就在这，欢迎 fork 去改。**

我们能保证的是：写出来的东西都经过验证，验证不了的都如实标注了。

---

## 能做什么

| 功能 | 状态 |
|---|---|
| 开机动画 + 桌面启动器 | ✅ 可用 |
| 8 个系统应用（设置/时钟/便签/计算器/文件/浏览器/诊断） | ✅ 可用 |
| **U 盘侧载自己的 `.wpy` 应用** | ⚠️ P3.14 已改进，**真机验证中** |
| 自研脚本语言 wemthon + 图形 API | ✅ 可用 |
| wemfs 块设备文件系统（掉电不丢） | ✅ 可用 |
| 触摸 / 物理按键 / 屏幕拼音键盘 | ✅ 可用 |
| Wi-Fi / 蜂窝 / USB 联网 | ⚠️ 代码在，**界面已隐藏，未完整验证** |
| 换开机第一屏（logo 分区） | ✅ 可用 |

---

## 快速开始

### 刷到手机上

下载 [`release/P3.14/`](./release/P3.14/) 里的镜像，或者直接用刷机包：

| 包 | 内容 |
|---|---|
| `flashable/wemAOS-P3.14-recovery.zip` | boot + logo（完整） |
| `flashable/wemAOS-P3.14-recovery-bootonly.zip` | 只有 boot（**第一次刷建议用这个**） |

**Recovery 刷入**：关机 → 按住 **音量+ + 电源键** 进 recovery → Install → 选 zip → 滑动确认

**fastboot 手动刷入**：关机 → 按住 **音量− + 电源键** 进 fastboot →
```bash
fastboot flash boot release/P3.14/wem-boot-p3.14.img
fastboot flash logo release/P3.14/wem-logo-mix2s.img   # 可选
fastboot reboot
```

完整步骤、救砖与回滚见 **[docs/flashing.md](./docs/flashing.md)**。

> ⚠️ 刷机前请把手机充到 **20% 以上**。低电量时高通 smblib 会禁止 OTG 对外供电。

### 写一个自己的应用

```python
# name:我的应用

def on_frame(t):
    wem.clear(0xFF0B0C10)
    wem.text(120, 300, "Hello wemAOS", 48, 0xFFF3EFE4)
```

存成 `myapp.wpy`，放进 U 盘根目录，手机上：设置 → **U盘安装应用** → 扫描安装。

开发期用 wemVM 在电脑上跑：

```bash
sh src/vm/build.sh
src/vm/build/wemvm --apps 你的目录 --check           # 语法校验
src/vm/build/wemvm --apps 你的目录 --run myapp --shot shots --fresh
```

详见 **[docs/app-development.md](./docs/app-development.md)**。

**想让 AI 帮你写应用？** 把 **[docs/AI-PROMPT.md](./docs/AI-PROMPT.md)** 整份贴给它就行。

---

## 文档

| 文档 | 内容 |
|---|---|
| **[docs/flashing.md](./docs/flashing.md)** | 刷机指南：zip / fastboot / 临时启动、救砖回滚、取日志 |
| **[docs/AI-PROMPT.md](./docs/AI-PROMPT.md)** | **给 AI 的完整上下文** —— 贴给它就能写 wemAOS 应用 |
| [docs/app-development.md](./docs/app-development.md) | 应用开发教程（人类向） |
| [docs/wemthon-syntax.md](./docs/wemthon-syntax.md) | wemthon 语法完整参考 |
| [docs/wpy-format.md](./docs/wpy-format.md) | `.wpy` 文件格式、命名规则、硬限制 |
| [docs/P3.14-release-notes.md](./docs/P3.14-release-notes.md) | P3.14 改动、验证状态、日志判读 |
| [src/vm/README.md](./src/vm/README.md) | wemVM 主机模拟器 |

---

## 目录结构

```
wemAOS/
├── README.md
├── NOTICE.md                 第三方成分与素材来源说明
├── LICENSE
├── docs/                     文档
├── flashable/                recovery 刷机包 + 打包脚本
│   ├── wemAOS-P3.14-recovery.zip
│   ├── wemAOS-P3.14-recovery-bootonly.zip
│   ├── mkzip.sh
│   └── build/                update-binary / updater-script 模板
├── release/P3.14/            镜像、校验值、取日志脚本
├── apps/                     示例应用（贪吃蛇等）
└── src/
    ├── build.sh              统一构建入口
    ├── p0/                   工具链：mkbootimg / mkinitramfs + 原厂内核
    ├── p1/                   syscall / 日志 / LED / DRM UAPI（head.c）
    ├── p2/                   wemthon 解释器 + 画布 + 字库
    ├── p3/                   ★ 主战场：wemfs / 应用层 / 系统外壳 / 网络栈
    │   ├── apps/             8 个系统应用 + lib.wpy
    │   ├── net/              网络栈（TLS / Wi-Fi / 蜂窝 / 固件加载）
    │   ├── host/             主机模拟器与单测（回归的全部来源）
    │   ├── tail.c            设备运行时尾段（唯一真源）
    │   └── udisk.h           U 盘侧载
    ├── splash/               P0 开机画面
    └── vm/                   wemVM 主机模拟器（macOS / Linux / Windows）
```

> ⚠️ **`src/p3/init.c` 是生成文件**，由 `p3/make_init.py` 从 `p1/head.c` + `p3/tail.c` + ... 拼出。
> **不要手改它** —— 改 `p3/tail.c`（真源）。

---

## 自己构建

需要 Android NDK（提供 aarch64 的 clang / lld）。

```bash
export ANDROID_NDK_HOME=/path/to/ndk/28.x/toolchains/llvm/prebuilt/<你的平台>
sh src/build.sh p3.14
```

产物在 `src/p3/build/stages/`。构建脚本会检查未定义符号，非 0 直接失败。

跑主机回归：

```bash
clang -O2 -DWEM_HOST_BUILD -DP3_HOST -I src/p3 -I src/p3/build -I src/p2 \
      -I src/p2/interp -I src/p2/font \
      src/p3/host/sim.c src/p2/font/build/font_mac.S -o /tmp/p3sim
P3_FRESH=1 /tmp/p3sim        # 期望输出 RESULT PASS fails=0
```

重新打包刷机 zip：

```bash
sh flashable/mkzip.sh
```

---

## 已知限制

- **只支持 Xiaomi Mi MIX 2S（polaris）**。内核 `Image.gz-dtb` 来自该机型原厂 boot，刷到其它机型无法启动。
- **P3.14 的 U 盘改动尚未真机验证** —— 只有编译期和主机模拟的验证。
- Windows 版 wemVM 已交叉编译完成，**未在真实 Windows 上运行**。
- 网络功能代码在但界面已隐藏，未完整验证。
- 刷机会失去官方保修。

---

## 许可证

Copyright (c) [2026] [Li Shuowen-LaswI Studio2013] — [MIT License](./LICENSE)。
第三方成分（内核、字体、AI 生成素材）见 [NOTICE.md](./NOTICE.md)。

---

## 免责声明

- 刷机有风险，可能导致设备损坏或数据丢失，**操作前请自行备份**。
- 本项目与 Xiaomi / Google 无关。
- 开发者不承担因使用本项目造成的任何损失。
