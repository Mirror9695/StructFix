# Changelog

## 0.1.3 (2027-01-02)

- 修复不满格水/岩浆上方紧贴不透明完整方块时顶面被错误剔除（#4）：顶面只被正上方同种液体剔除（垂直水柱），不透明方块不再剔除顶面；底面一定贴格、侧面一定贴格，仍按原规则被不透明完整方块剔除
- `AtlasBleedGuard` 的 mip 重建改回原版式 RGBA 平均（关闭 `preserveCutoutAlpha` 与 L3 `coarseMipDetail`），仅保留 L0 的 alpha=0 图集空洞沿色填充：世界中薄片类（红石粉/火把/植物）恢复 0.1.0 的原版跳变表现，不再在远处被撑成不透明色块；预览同时保留空洞补色防缝
- UV 防缝兜底改为动态选档：`AtlasBleedGuard` 为 `atlas.terrain` 记录上传代次与最近一次是否补洞（默认/已补洞 → 沿用 0.1.0 的 `span/512`；L3 观察到上传被跳过或失败 → `span/256`，沿用历史验证值；L1 AtlasPad 预留为 0），切换时日志输出 `[StructFix][uv] inset layer -> span/N`；图集代次变化时刷新图集尺寸缓存与流体 tile UV，兼容多人服务器资源包替换图集
- F9 抓帧防呆：采样阶段再按 F9 取消本次抓帧（已进入求解/保存阶段则不打断）；窗口失焦或退出全屏自动取消采样；非 F10 全屏预览按 F9 直接忽略并记日志，避免误抓当前界面
- `rule preview supersample` 回执去掉括号说明，仅保留「截图16x超采样：开/关」；默认配置变更：平滑光照默认开启（`smoothLight=true`），活塞动画默认 4 gt（`pistonDuration=4`）；旧配置（`configVersion < 15`）一次性迁移到新默认
- 修复在结构编辑器文本框（名称、范围、偏移等）输入时数字 0~6 与 F 会旋转视角并吞掉字符：窗口模式优先读取原版 `StructureEditorScreenController::mTextBoxEditing`，文本编辑中不响应视角热键（F10 全屏预览不受影响）
- 发布包：`bin/structfix-0.1.3.zip`，SHA-256 `df6574bcb7e7459ef1637234e26301433a1e126d383a61cb6add8d3607c781ab`

## 0.1.2 (2027-01-01)

- 修复结构预览方块边缘混入未初始化图集空洞颜色与 mip 串色：新增 StructFix 自有的地形图集空洞沿色填充与 4 级 mip 重建（`AtlasEdgePad` + `AtlasBleedGuard`，仅处理 `atlas.terrain`，tile 坐标与 UV 不变）；地形与活塞臂独立贴图统一按各自 rect span 应用 `span/512` 按比例内缩，消除紧贴 tile 边界的极细缝与活塞臂「标尺」效应（#3）
- 静默结束播报时若烧火把保持仍在进行中，追加提示「烧火把保持中...」（仅限本轮保持过自供电火把的结构，与「烧火把保持结束」口径一致）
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
