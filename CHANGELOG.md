# Changelog

## 0.1.2 (2027-01-01)

- 修复结构预览方块边缘混入未初始化图集空洞颜色与 mip 串色：新增 StructFix 自有的地形图集空洞沿色填充与 4 级 mip 重建（`AtlasEdgePad` + `AtlasBleedGuard`，仅处理 `atlas.terrain`，tile 坐标与 UV 不变）；地形与活塞臂独立贴图统一按各自 rect span 应用 `span/512` 按比例内缩，消除紧贴 tile 边界的极细缝与活塞臂「标尺」效应（#3）
- 静默结束播报时若烧火把保持仍在进行中，追加提示「烧火把保持中...」
- `scripts/release.ps1` 构建前自动把本机 xmake 缓存中的 `prelink.exe` 目录加入 PATH，避免 `Cannot find prelink.exe`

## 0.1.1 (2027-01-01)

- 修复 F9 透明 PNG 快照在窗口宽度非 64 像素倍数时整幅错位（#2）：回读行跨度改用 D3D12 对齐后的 `Footprint.RowPitch`，不再使用未对齐的 `RowSizeInBytes`
- 修复加载结构时自供电（信号源为自身）红石火把重新计数、输出约 1.6 s 半脉冲高频的问题（#1）：放置后把范围内熄灭状态的红石火把燃烧值钳到烧毁区（17）并观察 1 个红石 tick 分类——计数继续递增者判定为自供电，任其静默走到可复燃值（33）；计数不变者判定为被外部信号压灭（其他红石火把/红石块），恢复其原燃烧值，保持窗口在分类完成后立即结束（与侦测器/比较器窗口对齐）；自供电火把则在走到 33 或 40 gt 兜底时结束。仅当本轮保持过自供电火把时，窗口结束按「发送反馈」播报「烧火把保持结束」；之后收到外部输入或方块更新仍按原版规则复燃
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
