# StructFix × OptiPiston 适配说明

面向 OptiPiston 作者的对接文档，基于 StructFix v0.1.0。目标：消除两者共存时「活塞推动的方块消失一瞬」的视觉瑕疵，同时保留各自既有的平滑效果。

- 原作者：Mirror9695（<https://github.com/Mirror9695>），许可 AGPL-3.0（与 OptiPiston 一致）
- 测试基线：**Minecraft Bedrock 1.26.60.05 + LeviLamina 26.60.14**（Windows x64）

## 1. 冲突现象与根因

两模组都只改客户端渲染，且都会替活塞臂 / moving_block 的视觉表现负责：

- OptiPiston 的 proxy 接管会隐藏 piston arm 与 moving_block 的 block entity（BE），使 `block entities drawn` 计数在 3 / 4 / 5 间跳动。
- StructFix 在结构方块预览窗口 / F10 预览中有自己的 BE 缺席补画（日志 `piston arm BE missing from comps -> re-collected at (x,y,z)`）、MB 跨帧缓存 `g_mbCache`、静态网格隐藏集 `mbHiddenCells` / `g_mbHiddenCells`，以及 8³ 区块 quad 缓存。
- 双方对「何时由代理让位给真方块」的判定不同步时，表现为方块消失一瞬或重影：OptiPiston 的 proxy 结束/隐藏与 StructFix 的 `holdUntil` / `segLiveForHide` 所有权交接没对齐，或 BE 被隐藏导致 StructFix 观测不到活塞状态翻转、隐藏集错过重建。

## 2. 职责边界（StructFix 侧）

- **只做预览渲染**：不改世界、方块状态、红石时序与 native 活塞进度；不移动 actor、不写 BE 组件。
- **平滑来源**：`PistonArmPreview.cpp` 的视觉时钟 + 每活塞时间线 `PistonVisual`（QPC 秒），由段模型驱动；`config.json` `"pistonDuration"`（0.5~4 gt，0=关；默认 2），命令 `/structfix rule preview pistonduration <gt>`。
- **关键接口**：
  - `notePistonObserved(pistonPos, state, nativeProgress)`：BE 循环每帧调用，观测状态翻转并推进段；native 状态 1↔3 翻转时立即从当前 `cur` 转向新目标，段长 = `base × |target-cur|`，其中 `base` 取实测 native 翻转间隔（落在 `duration±50%` 内时），否则取配置时长。段必须跑完，不排队（排队会产生拍频）。
  - `notePistonObservedAt(...)` / `notePistonChainCells(...)`：界外活塞反查与可见链格登记，0.6.43 起 `observeExternalPistonsBeforeBuild()` 用结构 AABB±1 内的 MB 组件反查 `MovingBlockActor::mPistonBlockPos` 指向的界外 `PistonBlockActor`，复用同一套 `VisualLeg` 时间线，使界外活塞推入的 MB 也平滑。
  - `pistonVisualExt()`：提供当前视觉延伸值，供 MB 与自绘臂共享；`pistonVisuallyAnimating()` / `pistonAnimatingSignature()` 决定静态网格隐藏集与重建时机。
  - `pistonDuration` 每 0.5~4 gt 热重读；`holdUntil` / `segLiveForHide` 保证视觉腿到达后、真方块落地前继续持有所有权，真方块落地即释放。
- **隐藏集与缓存前提**：`buildInto` 对 `pistonVisuallyAnimating(p)` 为真的活塞隐藏 `piston+F`、`piston+2F`；`hiddenSig` 变化触发重建。8³ 区块 quad 缓存假设计算几何的世界变化均发 `BlockChangedEvent`，影响半径严格 1 格（6 邻面剔除 + 液体 3×3 角高度）；方向光切换（`g_dirLightEpoch`）、serial、隐藏集变化走全量重建。
- **渲染层序**：opaque 方块层 → BEs（自绘臂 batch + 非 blend MB）→ actors → bbox → 半透明层（玻璃/水）→ blend MB → gizmo；移动玻璃必须与静态玻璃同 pass 以避免 z-fight / 透臂。

## 3. 代码地图

| 文件 | 角色 |
|---|---|
| `src/mod/PistonArmPreview.cpp/.h` | 视觉时钟与每活塞时间线、自绘臂几何/贴图/批渲染、`pistonVisualExt` / `pistonAnimatingSignature` / `setPistonAnimDuration`、MB 输入与跨帧缓存 |
| `src/mod/MaxPreview.cpp/.h` | `buildInto`（8³ chunk quad 缓存、`mbHiddenCells`、`hiddenSig`）、`observeExternalPistonsBeforeBuild`、`drawBlockEntities`（BE 循环、缺席补画、`fillMovingBlocksFromCache`、臂与 MB 批渲染）、`drawOverlayImpl`（层序与 blend MB） |
| `src/mod/PreviewCommon.h`、`PreviewLight.inc` | 方向向量、位置哈希、法线压平、配置读取、固定面亮度表 |
| `src/mod/SilenceManager.cpp/.h` | 配置读写与迁移、`pistonDuration` / `directionLight` / `feedback` 持久化 |

## 4. 建议的三条适配接口（按优先级）

1. **预览期避让（最省事）**：在结构方块界面打开或 F10 全屏预览期间，OptiPiston 对结构 AABB（含 ±1 外壳）内的活塞暂停 proxy 接管，把渲染完全交给 StructFix；退出预览后恢复。双方都不用交换内部状态，冲突面最小。
2. **只读视觉状态共享**：OptiPiston 暴露只读的接管状态与当前视觉进度 / 延伸值（或接收 StructFix 的 `pistonVisualExt()`），让两者的时间线在同一时钟上对齐；适合希望两模组在非预览场景也协同的情况。
3. **明确所有权交接点**：约定 `(piston+F, piston+2F)` 与落地格在「视觉腿终点」和「真方块落地」两个时刻之间由谁持有，避免双方同时绘制或同时撤出。StructFix 侧现行规则是腿终点释放、未落地时由 `holdUntil` 继续持有、落地即释放。

## 5. 复现、版本约束与日志采集

**版本约束**：`src/mod/StructFixMod.cpp:458-459` 有两个按 1.26.60.05 客户端定位的 RVA hook（`kEditorDataSaveRva = 0x776ade0`、`kEditorDataLoadRva = 0x776a560`），带 prologue 校验；在其他版本上地址解析为 0 并安全跳过。适配联调请使用同一游戏版本与 LeviLamina 26.60.14。

**复现步骤**：同一实例安装 OptiPiston + StructFix → 进入世界，打开结构方块界面（或按 F10 全屏预览）→ 在结构范围内外推活塞（普通 / 粘性、连推、 repush）→ 观察推动中的方块是否在落位前消失一瞬，或出现代理与真方块重影。

**日志采集**（位于游戏实例的 `logs/latest.log`）：
- 启动后 3 分钟为 `verboseLogging()` 窗口，诊断行与 `diagLogCapped` / `diagLogOnce` 在此窗口内输出，之后自动收敛为零噪声。
- `piston arm BE missing from comps -> re-collected at (x,y,z)`：BE 缺席补画命中。
- `handover-window`：`badFrames` / `staleFrames` 统计代理与真方块的交接窗口。
- `mb external-timeline`、`mb native-fallback`：界外活塞 MB 的平滑时间线与离散兜底命中率；适配生效后 `native-fallback drawn` 应趋近 0。
- `bench [auto]`：体积 ≥ 512 格自动 10s 滚动采样，输出 `build` / `upload` / `draw` / `blockEnt` 与 `bench stages`、`bench be-stages`（结构编辑界面与 F10 期间无法输入指令，故为自动采集）。

---

Copyright (c) 2026 Mirror9695. Licensed under AGPL-3.0; 分发修改版请保留版权声明、标注修改并提供对应源代码。
