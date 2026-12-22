# wemAOS 刷机指南

> 适用版本：**P3.14** · 目标设备：**Xiaomi Mi MIX 2S（polaris）**
>
> ⚠️ **刷机有风险，操作前请务必完整阅读本文，并备份重要数据。**

---

## 零、开始之前

### 需要准备

| 项 | 要求 |
|---|---|
| 手机 | Xiaomi Mi MIX 2S（代号 polaris），已解锁 Bootloader |
| 电脑 | Windows / macOS / Linux，装好 `adb` 和 `fastboot` |
| 数据线 | 能传数据的 USB 线（**不要用只能充电的线**） |
| 电量 | **20% 以上**（低于此电量刷机可能中途断电变砖） |
| Recovery | TWRP / OrangeFox / SHRP 等第三方 recovery（zip 刷入方式需要） |

### 两个包，选一个

| 包 | 内容 | 建议 |
|---|---|---|
| `wemAOS-P3.14-recovery.zip` | boot + logo（换开机第一屏） | 想完整体验 |
| `wemAOS-P3.14-recovery-bootonly.zip` | 只有 boot | **第一次刷建议用这个**，不动第一屏更安全 |

> `logo` 分区是开机第一屏。刷坏了不会变砖，但会黑屏/花屏，需要用 fastboot 重刷。
> 第一次刷机建议先用 boot-only 包验证能进系统，再刷完整包。

---

## 一、方式 A：Recovery 刷入 zip（推荐）

### 1. 把 zip 传到手机

任选一种：

- **数据线 + adb**：
  ```bash
  adb push wemAOS-P3.14-recovery.zip /sdcard/
  ```
- **U 盘 + OTG**：把 zip 拷进 U 盘，用 OTG 线插到手机上
- **直接拷**：手机连电脑选「文件传输」，把 zip 拖进内部存储

### 2. 进 Recovery

**关机后，按住 `音量+` 和 `电源键` 不放**，直到屏幕亮起进入 recovery 界面。

> - `音量+` + `电源键` = **Recovery**
> - `音量−` + `电源键` = **Fastboot**（别按错）
>
> 屏幕亮起后可以松开电源键，`音量+` 继续按住直到进入 recovery。

### 3. 刷入

在 recovery 主菜单：

1. 点 **Install**（安装）
2. 找到并选中 `wemAOS-P3.14-recovery.zip`
3. **不要勾选**「Zip Signature Verification」（签名校验）—— 本包未签名
4. 滑动确认刷入

### 4. 看日志

刷入过程中屏幕会滚动输出。请重点看这几行：

```
>> 校验 boot.img...
   boot.img  26849280 字节  magic=ANDROID!
   boot 分区 = /dev/block/bootdevice/by-name/boot
>> 备份原分区到 /sdcard/wemAOS-backup
>> 刷入 boot...
>> 刷入 logo（第一屏）...
>> 回读校验...
   boot 回读 OK
==============================================
  wemAOS P3.14 安装完成
==============================================
```

**脚本会自动做这些事**（不需要你手动操作）：

- 校验 `boot.img` 的 `ANDROID!` magic —— 不是合法 boot 镜像直接拒刷
- 检查镜像大小是否超过分区容量
- **把原来的 boot / logo 分区备份到 `/sdcard/wemAOS-backup/`**
- 写完后回读校验，失败会明确报错

任何一步失败会**立即中止并保留原分区**，不会留下写了一半的状态。

### 5. 重启

点 **Reboot** → **System**。

> **首次开机较慢（约 10~20 秒），属正常** —— 要初始化数据区。

---

## 二、方式 B：fastboot 手动刷入

不需要第三方 recovery，只要 Bootloader 已解锁。

### 1. 进 Fastboot

**关机后，按住 `音量−` 和 `电源键` 不放**，直到出现 FASTBOOT 字样。

确认电脑能连上：

```bash
fastboot devices
```

应该能看到一行设备号。

### 2. 刷 boot

```bash
fastboot flash boot wem-boot-p3.14.img
```

### 3. 刷 logo（可选）

```bash
fastboot flash logo wem-logo-mix2s.img
```

> 只想换系统不换第一屏，**跳过这步**。

### 4. 重启

```bash
fastboot reboot
```

---

## 三、方式 C：临时启动（不写分区，最安全）

**只想试一下、不改手机**，用这个。重启后自动恢复原系统。

```bash
# 关机 → 按住 音量− + 电源键 进 fastboot
fastboot boot wem-boot-p3.14.img
```

> 前提是 `boot.img` 的内核与手机当前内核兼容。本包的 `Image.gz-dtb` 来自 MIX 2S 原厂 boot，
> 刷到其它机型会无法启动。

---

## 四、开机后怎么用

### 1. 界面

wemAOS 启动后直接进启动器（桌面），有 8 个系统应用：
设置 / 时钟 / 便签 / 计算器 / 文件 / 浏览器 / 诊断。

### 2. 装自己的应用（U 盘侧载）

1. 把 `xxx.wpy` 放进 **U 盘根目录**
   - 支持 FAT32 / **exFAT** / ext4；**NTFS 不支持**
2. 用 OTG 线把 U 盘插到手机上
3. 打开 **设置 → U盘安装应用 → 扫描安装**
4. 装好的应用会出现在启动器上，长按可卸载

**注意事项**：

- **先把手机充到 20% 以上**。低电量时高通 smblib 会禁止 OTG 对外供电，
  这是硬件保护，代码绕不过去 —— 表现为「插了 U 盘没反应」。
- 文件名去掉 `.wpy` 就是应用 id，必须匹配 `[a-z0-9_-]{1,12}`，
  且不能与系统应用重名（`home` `settings` `clock` `notes` `calc` `files` `browser` `diag`）。
- 破损的 `.wpy` 会被编译校验拦下并回显错误原文；不合规文件名直接跳过。
- macOS 会在 FAT/exFAT 盘上生成 `._xxx.wpy` 伴生文件，它也会被扫到，
  但 id 含 `.` 不合规 → 侧载器跳过并打一行 `ud: skip bad name`。**无害，不用管。**

### 3. 电源菜单

长按电源键（或在桌面下拉）可关机 / 重启 / 进 recovery / 进 fastboot。

---

## 五、救砖与回滚

### 情况 1：刷完能进 fastboot，但进不了系统

用备份恢复：

```bash
# 关机 → 按住 音量− + 电源键 进 fastboot
fastboot flash boot /sdcard/wemAOS-backup/boot-<时间戳>.img
fastboot flash logo /sdcard/wemAOS-backup/logo-<时间戳>.img
fastboot reboot
```

> 备份文件在手机内部存储 `/sdcard/wemAOS-backup/`，用数据线或 TWRP 的文件管理取出来。

### 情况 2：第一屏花屏 / 黑屏，但能进 fastboot

只是 `logo` 分区坏了，系统没坏：

```bash
fastboot flash logo wem-logo-mix2s.img
# 或者刷回备份
fastboot flash logo logo-<时间戳>.img
```

### 情况 3：完全没反应（硬砖）

MIX 2S 有高通 9008 模式，用数据线按住特定组合键连电脑，用 MiFlash / QFIL 线刷原厂包。
**这已经超出本项目范围**，请参考小米官方线刷教程。

### 情况 4：想退回原厂系统

刷回原厂 `boot.img` 即可（从原厂线刷包提取，或用你刷机前的备份）。

---

## 六、怎么取日志（报问题时必须附上）

wemAOS 会把运行日志写进 `logdump` 分区。

```bash
# 手机开机并连上电脑（adb 可用）
adb pull /dev/block/by-name/logdump ./logdump
```

然后用仓库里的脚本解析：

```bash
cd release/P3.14
python3 extract.py ./logdump
```

脚本会打印日志版本、关键行和计数。

> ⚠️ **一定要传路径**。脚本不传参数会直接报错退出（故意的），
> 免得像之前那样误读了几天的旧文件。
> 脚本还会检查日志里的版本标识，对不上会明确警告。

---

## 七、校验镜像完整性

刷之前建议核对 SHA256：

```bash
shasum -a 256 release/P3.14/wem-boot-p3.14.img
shasum -a 256 release/P3.14/wem-logo-mix2s.img
```

应与 `release/P3.14/SHA256SUMS.txt` 一致。

---

## 八、已知限制（诚实说明）

| 项 | 状态 |
|---|---|
| 目标设备 | **只支持 Xiaomi Mi MIX 2S（polaris）**。内核 `Image.gz-dtb` 来自该机型原厂 boot |
| 网络 | Wi-Fi / 蜂窝 / USB 联网的代码在，但**界面已隐藏**，未完整验证 |
| U 盘侧载 | P3.14 已改进识别与角色切换逻辑，**真机行为仍在验证中** |
| 保修 | 刷机会失去官方保修 |

---

## 九、按键速查

| 操作 | 按键 |
|---|---|
| 进 **Recovery** | 关机后按住 **音量+** + **电源键** |
| 进 **Fastboot** | 关机后按住 **音量−** + **电源键** |
| 应用内 | 音量+ = `114`，音量− = `115`（`on_key(code)` 收到） |
