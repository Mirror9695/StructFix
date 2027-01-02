# Changelog

## 0.1.3 (2027-01-02)

- 修复不满格水/岩浆上方紧贴不透明完整方块时顶面被错误剔除（#4）：顶面只被正上方同种液体剔除（垂直水柱），不透明方块不再剔除顶面；底面一定贴格、侧面一定贴格，仍按原规则被不透明完整方块剔除
- `AtlasBleedGuard` 仅对 `atlas.terrain` 的 L0 做 alpha=0 图集空洞沿色填充，L1+ 保持引擎原版 mip 链（不再重建）：世界与预览的薄片类（红石粉/火把/植物）恢复 0.1.0 的原版模糊临界角度与跳变表现，不再在远处被撑成不透明色块或出现明显天蓝色；L0 补色 + `span/512` 双重保险继续堵住近景缝
- 实现与 AtlasPad 的松耦合自检契约：`AtlasBleedGuard` 只读观察 `TextureAtlas::mPaddingMode`，检测到引擎自带沿色 padding 的图集（`PaddingMode=0`，如 AtlasPad 修复模组生效）时让出自己的上传 hook，预览 UV 内缩降为 0；未检测到时完全维持 L0 补色 + `span/512` 兜底。两侧零代码依赖
- UV 防缝兜底改为动态选档：`AtlasBleedGuard` 为 `atlas.terrain` 记录上传代次与最近一次是否补洞（引擎 padded atlas → 0；默认/已补洞 → 沿用 0.1.0 的 `span/512`；L3 观察到上传被跳过或失败 → `span/256`，沿用历史验证值），切换时日志输出 `[StructFix][uv] inset layer -> span/N`；图集代次变化时刷新图集尺寸缓存与流体 tile UV，兼容多人服务器资源包替换图集
- F9 抓帧防呆：采样阶段再按 F9 取消本次抓帧（已进入求解/保存阶段则不打断）；窗口失焦或退出全屏自动取消采样；非 F10 全屏预览按 F9 直接忽略并记日志，避免误抓当前界面
- `rule preview supersample` 回执去掉括号说明，仅保留「截图16x超采样：开/关」；默认配置变更：平滑光照默认开启（`smoothLight=true`），活塞动画默认 4 gt（`pistonDuration=4`）；旧配置（`configVersion < 15`）一次性迁移到新默认
- 修复在结构编辑器文本框（名称、范围、偏移等）输入时数字 0~6 与 F 会旋转视角并吞掉字符：窗口模式优先读取原版 `StructureEditorScreenController::mTextBoxEditing`，文本编辑中不响应视角热键（F10 全屏预览不受影响）
- 修复活塞臂预览在 AtlasPad / 引擎 padded atlas 生效时出现接缝：新增私有 padding 活塞臂贴图 `PistonArmSheetPad`——在原版 `pistonArm.png` / `pistonArmSticky.png` 上传时同步生成一张 128×128 的独立贴图（16 个 face rect 重排为互不接触的槽位、每槽四周 4px 沿色外扩），注册到 `textures/structfix/pistonArm*Padded.png`；预览优先绑定该贴图并实现活塞臂 UV **零内缩**，原版贴图逐字节不变（世界中活塞臂不受影响）。原版贴图兜底路径的内缩固定为 `span/512`，不再跟随地形图集的动态内缩（此前正是这一耦合在 AtlasPad 生效时把活塞臂内缩一并归零而暴露接缝）
- 发布包：`bin/structfix-0.1.3.zip`，SHA-256 `82a42ee611da2030fe14cc059ab2fa8be2fa9c92b2bc24ff6e7b8f738e94ff7e`（活塞臂 padded sheet 修复后需重新打包，SHA 以重打包为准）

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
