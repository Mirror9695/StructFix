# Changelog

## 0.1.1 (2027-01-01)

- 修复 F9 透明 PNG 快照在窗口宽度非 64 像素倍数时整幅错位（#2）：回读行跨度改用 D3D12 对齐后的 `Footprint.RowPitch`，不再使用未对齐的 `RowSizeInBytes`
- 修复加载结构时自供电（信号源为自身）红石火把重新计数、输出约 1.6 s 半脉冲高频的问题（#1）：放置后 40 gt 窗口内把范围内处于熄灭状态的红石火把燃烧值钳制到烧毁区（17），使其静默走到可复燃值（33），不再翻转输出；之后收到外部输入或方块更新仍按原版规则复燃
- 清理公开源码注释里遗留的内部旧版本号，注释只描述功能与原因
- 补齐工程文件：`.clang-format` / `.clang-tidy` / `.clangd`、`.github/` Issue 与 PR 模板；新增 `scripts/release.ps1`（构建、版本一致性校验、可选部署与打包）
- `.gitignore` 增加 `*.pdb`、`*.zip`；`VERSION` 末尾补换行；移除 `StructFixMod.h` 中未实现卸载钩子的模板 TODO

## 0.1.0 (2026-12-30)

首个公开版本。遵循 Semantic Versioning：0.x 阶段接口仍可能调整，待与 OptiPiston 适配稳定后再发布 1.0.0。

- 结构方块加载修复：侦测器静默窗口、比较器冻结窗口、残留水清理、结构生成拦截、侦测器屏蔽（obmute）与全服反馈
- 结构方块界面与 F10 全屏自绘预览：平滑活塞臂与移动方块（含界外活塞反查时间线）、静态方块与活塞臂统一方向光开关、8³ 区块 quad 缓存与增量重建
- 统一 `/structfix` 命令树：`/structfix status` 为唯一查询入口，时间单位统一 `gt`，回执「键：值 / 开|关」
- 面向 OptiPiston 作者的适配说明见 `ADAPTATION.md`

Copyright (c) 2026 Mirror9695 (<https://github.com/Mirror9695>) · AGPL-3.0
