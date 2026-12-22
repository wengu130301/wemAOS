# 示例应用

这里的 `.wpy` 都可以直接拷到 U 盘根目录侧载安装。

> **目录里故意不放 `lib.wpy`** —— 与真机侧载条件完全一致。
> 系统应用共用的 `lib.wpy` 侧载时不会自动拼上，用了会报「未定义的变量」。

| 文件 | 说明 |
|---|---|
| `snake.wpy` | 贪吃蛇。滑动画布 / 屏幕方向键 / 音量键都能玩；最高分持久化 |
| `counter.wpy` | 计数器。演示按钮命中测试、按键、持久化 |

## 试跑

```bash
../src/vm/build/wemvm --apps . --check                     # 语法校验
../src/vm/build/wemvm --apps . --run snake --shot shots --fresh
```

## 装机

1. 拷到 U 盘**根目录**（FAT32 / exFAT / ext4，NTFS 不行）
2. 手机：设置 → **U盘安装应用** → 扫描安装

> 测 U 盘前把手机充到 **20% 以上** —— 低电量时高通 smblib 会禁止 OTG 对外供电。

## 自己写

- 想自己动手：[../docs/app-development.md](../docs/app-development.md)
- 想让 AI 帮你写：把 [../docs/AI-PROMPT.md](../docs/AI-PROMPT.md) 整份贴给它

## 两个必踩的坑

1. **列表的 `==` / `in` 是按引用的** —— 别用 `[[x, y]]` 存二维坐标，
   编码成整数 `cell = y * COLS + x`。
2. **字库只有 ASCII + 常用中文** —— `"−1"`（U+2212）会显示成 `?1`，算术符号用 ASCII。
