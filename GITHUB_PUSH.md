# 推送到 GitHub

仓库地址：<https://github.com/wengu130301/wemAOS>

---

## 一、开源前必须处理的三件事

这几项**有许可风险**，建议推之前处理掉（详见 [NOTICE.md](./NOTICE.md)）：

| # | 问题 | 处理办法 |
|---|---|---|
| 1 | ~~点阵字库派生自 Apple 专有字体~~ **已解决** | 已换用 Noto Sans CJK（OFL 1.1），许可全文随仓库附带 |
| 2 | **拼音词典来源不明** | 核实 `src/p3/tools/pinyin_dict_notone.js` 的出处与许可，补进 NOTICE |
| 3 | **LICENSE 还是占位** | 去 <https://choosealicense.com/> 选一个，替换 `LICENSE` 内容 |

> 第 1 项不处理就公开分发，严格来说有风险。
> 如果你决定先推上去再说，请至少在 README 里保留这段说明。

---

## 二、推送步骤

```bash
cd /Users/wenwen/WorkBuddy/2026-12-22-21-37-39/wemAOS

# 1. 初始化
git init
git branch -M main

# 2. 确认大文件与忽略项
git status --short | head -50
du -sh .

# 3. 首次提交
git add .
git commit -m "wemAOS P3.14: 自研手机系统（AI 辅助项目）

- 源码：p0/p1/p2/p3/splash/vm，已剥离注释里的版本考古叙事
- 镜像：release/P3.14/（boot + logo + SHA256）
- 刷机包：flashable/（完整版 + boot-only）
- 文档：docs/（wemthon 语法 / .wpy 格式 / 应用开发 / 刷机指南 / AI 整合文档）
- 示例应用：apps/（贪吃蛇 / 计数器）

验证：设备端 aarch64 静态编译未定义符号 0；主机回归 RESULT PASS fails=0；
从干净状态重建的镜像与 release 逐字节一致。
真机 U 盘行为尚未验证。"

# 4. 关联远程并推送
git remote add origin https://github.com/wengu130301/wemAOS.git
git push -u origin main
```

---

## 三、关于体积

仓库约 **184 MB**：

| 部分 | 大小 | 说明 |
|---|---|---|
| `src/p3/art/src/*.png` | 43 MB | AI 生成的图标原图（`make_art.py` 的输入） |
| `release/P3.14/` | 47 MB | boot 26 MB + logo 20 MB |
| `flashable/*.zip` | 34 MB | 两个刷机包 |
| `src/p0/artifacts/Image.gz-dtb` | 25 MB | 原厂内核 |

单文件都没超 GitHub 的 100 MB 限制，**普通 push 可以直接推**。

如果嫌 clone 慢，可以考虑：

- 把 `src/p3/art/src/` 排除（但这样 `make_art.py` 就没法重跑，只能用现成的 `art_assets.h`）
- 用 Git LFS 管理 `*.img` / `*.zip`

---

## 四、推送后建议

1. **在仓库设置里选许可证**（Settings → General → License）
2. **加 Topics**：`operating-system` `arm64` `xiaomi` `mix2s` `self-hosted` `wemthon`
3. **写一句仓库简介**：`自研手机操作系统（AI 辅助项目）· Xiaomi Mi MIX 2S`
4. **建一个 Release**，把 `flashable/*.zip` 和 `release/P3.14/*.img` 传上去，
   方便别人直接下载（不用 clone 整个仓库）
5. **置顶一条 Issue** 说明「本项目大量使用 AI 辅助」，省得被反复问

---

## 五、发布 Release 的建议文案

**Tag**：`v3.14` 或 `P3.14`

**标题**：`wemAOS P3.14`

**正文**：

```markdown
## wemAOS P3.14

⚠️ **本项目大部分代码由 AI 辅助写成。不喜勿喷。**

### 下载

| 文件 | 说明 |
|---|---|
| `wemAOS-P3.14-recovery-bootonly.zip` | **推荐第一次刷** · 只刷 boot |
| `wemAOS-P3.14-recovery.zip` | boot + logo（会换开机第一屏） |
| `wem-boot-p3.14.img` | boot 镜像（fastboot 用） |
| `wem-logo-mix2s.img` | 第一屏镜像（可选） |

### 刷机

**Recovery**：关机 → 按住 **音量+ + 电源键** → Install → 选 zip → 不要勾签名校验

**fastboot**：关机 → 按住 **音量− + 电源键** →
`fastboot flash boot wem-boot-p3.14.img` → `fastboot reboot`

**临时试用**：`fastboot boot wem-boot-p3.14.img`（不写分区）

### 校验

```
1d3bfdf5b48d90176d4f4b41a77a4cc21103dc713ab3794a2706457c6a086827  wem-boot-p3.14.img
790651645bf98a7dd6ebefcd380af0459b051a254626a7931653a8ffa168938a  wem-logo-mix2s.img
```

### 已知限制

- 只支持 Xiaomi Mi MIX 2S（polaris）
- **U 盘侧载的真机行为尚未验证**
- 网络功能界面已隐藏，未完整验证
- 详见 [docs/P3.14-release-notes.md](docs/P3.14-release-notes.md)
```
