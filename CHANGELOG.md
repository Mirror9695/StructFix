# Changelog

## 0.1.1 (2027-01-01)

- 修复 F9 透明 PNG 快照在窗口宽度非 64 像素倍数时整幅错位（#2）：回读行跨度改用 D3D12 对齐后的 `Footprint.RowPitch`，不再使用未对齐的 `RowSizeInBytes`

## 0.1.0 (2026-12-30)

首个公开版本。遵循 Semantic Versioning：0.x 阶段接口仍可能调整，待与 OptiPiston 适配稳定后再发布 1.0.0。

- 结构方块加载修复：侦测器静默窗口、比较器冻结窗口、残留水清理、结构生成拦截、侦测器屏蔽（obmute）与全服反馈
- 结构方块界面与 F10 全屏自绘预览：平滑活塞臂与移动方块（含界外活塞反查时间线）、静态方块与活塞臂统一方向光开关、8³ 区块 quad 缓存与增量重建
- 统一 `/structfix` 命令树：`/structfix status` 为唯一查询入口，时间单位统一 `gt`，回执「键：值 / 开|关」
- 面向 OptiPiston 作者的适配说明见 `ADAPTATION.md`

Copyright (c) 2026 Mirror9695 (<https://github.com/Mirror9695>) · AGPL-3.0
