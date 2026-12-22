# NOTICE — 第三方成分与素材来源

本仓库并非全部内容都是原创。下列成分来自第三方或由第三方工具生成，
开源前请确认你接受它们的许可条件。

---

## 一、原厂内核（GPL-2.0）

| 文件 | 说明 |
|---|---|
| `src/p0/artifacts/Image.gz-dtb` | Linux **4.9.337 `-perf`**，aarch64，内核 + DTB 合一 |
| `src/p0/artifacts/kernel.config` | 对应的内核配置 |

- **来源**：Xiaomi Mi MIX 2S（polaris）**原厂 boot 镜像**里提取，**未做任何修改**。
- **许可**：Linux 内核是 **GPL-2.0**。上游源码见
  [LineageOS/android_kernel_xiaomi_sdm845](https://github.com/LineageOS/android_kernel_xiaomi_sdm845)。
- **影响**：wemAOS 自身代码不修改内核，只是把它作为 boot 镜像的 kernel 段原样打包。
  因此本仓库**没有**衍生 GPL 义务 —— 但如果你修改了内核，就必须以 GPL-2.0 公开修改后的源码。

---

## 二、点阵字库（SIL OFL 1.1，可公开分发）

| 文件 | 说明 |
|---|---|
| `src/p2/font/fonts/NotoSansCJKsc-Regular.otf` | 字体源文件，Noto Sans CJK SC Regular |
| `src/p2/font/fonts/NotoSansCJKsc-OFL.txt` | 该字体的 OFL 1.1 许可全文 |
| `src/p2/font/build/font.bin` | 16px / 32px 点阵字库，ASCII + GB2312 全字符（7547 个） |
| `src/p2/font/build/font_lnx.S` / `font_mac.S` | 把 `font.bin` 链进 ELF 的汇编桩 |

- **生成方式**：`src/p2/font/gen_font.py` 用 PIL 把 `NotoSansCJKsc-Regular.otf`
  栅格化成 1-bit 位图。`cell_h`（16px 槽 21 行 / 32px 槽 40 行）与 `baseline`
  由脚本按**全字符集实测墨迹范围**求出，保证所有字形上下都不被裁切。
- **来源**：[Noto Sans CJK](https://github.com/notofonts/noto-cjk)（Google / Adobe 联合开发），
  许可为 **SIL Open Font License 1.1**，全文见 `src/p2/font/fonts/NotoSansCJKsc-OFL.txt`。
- **OFL 1.1 要点**：允许自由使用、修改、再分发（包括打包进固件镜像），
  不可单独出售字体本身，衍生字体不得使用保留字体名（Noto 未声明 Reserved Font Name）。
  再分发时需保留许可文本 —— 本仓库已附。
- **换字体**：`WEM_FONT=/path/to/Font.otf python3 src/p2/font/gen_font.py`，
  脚本会自动重算 `cell_h` 与基线，装不下时会报错而不是静默裁切。

---

## 三、AI 生成的美术素材

| 路径 | 说明 |
|---|---|
| `src/p3/art/src/*.png` | 11 张 2048×2048 墨迹图标与 logo 原图 |
| `src/p3/art/mask/*.png` | 提取出的 4-bit alpha 墨迹蒙版 |
| `src/p3/art_assets.h` | 编译进镜像的 C 数组（由 `make_art.py` 生成） |
| `src/p3/fastboot_mask_data.py` | Fastboot 屏字标蒙版 |
| `src/p3/build/logo/*.jpg` | 第一屏预览图 |

- **来源**：**AI 图像生成**（豆包）生成的水墨风格图标与 logo。
- **处理**：`src/p3/make_art.py` 去掉了原图右下角的生成式水印，
  提取墨迹覆盖率蒙版，生成 `art_assets.h`。
- **⚠️ 提示**：AI 生成图像的版权归属在不同司法辖区存在争议。
  如果你打算商用或严格要求权利清晰，建议替换成自己绘制或明确授权的素材。

---

## 四、拼音词典（MIT）

| 文件 | 说明 |
|---|---|
| `src/p3/tools/pinyin_dict_notone.js` | 6763 个常用汉字的无声调拼音词典，支持多音字，按使用频率排序 |
| `src/p3/pinyin_data.h` | 由 `make_pinyin.py` 从上面那份词典生成的 C 数组 |

- **来源**：[sxei/pinyinjs](https://github.com/sxei/pinyinjs) 的 `pinyin_dict_notone.js`，
  该仓库许可为 **MIT**（已核验 GitHub API：license spdx = MIT，2.7k stars）。
- **影响**：MIT 允许再分发，需保留版权与许可声明 —— 本节即为该声明。

---

## 五、自研内容

除上述四项外，本仓库的代码与文档均为本项目自研：

- `src/p1/` `src/p2/` `src/p3/` `src/splash/` `src/vm/` 的全部源码
- wemthon 解释器、wemfs 文件系统、图形栈、应用层、网络栈
- wemVM 主机模拟器
- `docs/` 全部文档
- `flashable/` 刷机脚本
- `apps/` 示例应用

**这些代码大量使用了 AI 辅助**，详见 [README.md](./README.md) 开头的声明。

---

## 六、开源前 checklist

- [x] 字库已换成开源的 Noto Sans CJK（OFL 1.1）
- [x] `pinyin_dict_notone.js` 的来源与许可已补上（sxei/pinyinjs，MIT）
- [ ] 确认是否接受 AI 生成美术素材的版权状态（见第三节，商用需自行替换）
- [ ] 确认原厂内核（GPL-2.0）的使用方式符合你的分发计划
- [x] 已选定并填写 [LICENSE](./LICENSE)（MIT，Copyright (c) [2026] [Li Shuowen-LaswI Studio2013]）
