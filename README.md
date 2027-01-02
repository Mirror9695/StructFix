# StructFix

面向 **Minecraft Bedrock 1.26.60.05 + LeviLamina 26.60.14（Windows x64）** 的纯客户端模组：修复结构方块加载问题，并在结构方块界面与 F10 全屏预览中提供自绘预览渲染（平滑活塞臂 / 移动方块、平滑光照 AO、8³ 区块 quad 缓存）。

- 版本：`0.1.3`（`VERSION` 为唯一版本权威）
- 原作者：**Mirror9695**（游戏 ID）· <https://github.com/Mirror9695>
- 许可：**AGPL-3.0**，详见 `LICENSE`。分发修改版必须继续使用 AGPL-3.0 并提供对应源代码；请保留版权声明并标注修改。
- 与 OptiPiston 的适配说明见 [`ADAPTATION.md`](ADAPTATION.md)。

## 构建

依赖：Windows x64、xmake 3.0+、LLVM（clang-cl 加入 PATH）、Visual Studio 2022 C++ 桌面工作负载（Windows SDK）、LeviLamina 26.60.14。

```powershell
xmake repo -u
xmake f -y -p windows -a x64 -m release --target_type=client
xmake -y
```

`xmake.lua` 使用官方包仓库 `https://github.com/LiteLDev/xmake-repo.git`；构建产物由 `levibuildscript/modpacker` 打包，顶层为 `manifest.json` + `structfix.dll`。

辅助脚本 `scripts/release.ps1`（PowerShell）：

```powershell
# 只构建
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1
# 一致性校验：版本 5 处同步 + 发布 zip 与 CHANGELOG 校验
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Check
# 构建并部署到实例目录（若游戏仍在运行，脚本会先结束 Minecraft.Windows）
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -DeployDir "<实例>\mods\structfix"
# 打包发布 zip（确认后执行，SHA-256 记入 CHANGELOG）
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -NoBuild -Package
```

> 注意：`src/mod/StructFixMod.cpp` 中的两个 RVA hook（`kEditorDataSaveRva = 0x776ade0`、`kEditorDataLoadRva = 0x776a560`）按 1.26.60.05 客户端定位并做 prologue 校验；换其他游戏版本时地址解析为 0 并安全跳过，不会崩溃，但对应修复不生效。

## 命令

统一前缀 `/structfix`，回执风格为「键：值 / 开|关」，时间单位统一 `gt`。`/structfix status` 是唯一查询入口，按加载 / 屏蔽与反馈 / 预览分 3 行输出全部 13 项状态。

```
/structfix status
/structfix on | off
/structfix obmute on | off
/structfix rule load observer <gt>        /structfix rule load comparator <gt>
/structfix rule load waterclean <true|false>
/structfix rule load blockspawn <true|false>
/structfix rule obmute <world|chunk>
/structfix rule feedback <true|false>
/structfix rule preview <true|false>
/structfix rule preview bboxf10 <true|false>
/structfix rule preview resetview <true|false>
/structfix rule preview pistonduration <gt>
/structfix rule preview smoothlight <true|false>
/structfix rule preview supersample <true|false>
```

`rule feedback false` 抑制全服播报与 `on/off`、`obmute on/off` 回执；`status` 与 `rule` 回执始终可见。

`rule preview smoothlight`（默认开）= 静态预览网格的逐顶点环境光遮蔽（原版"平滑光照"观感）：角落与凹陷处变暗，亮度曲线按原版 1.0/0.8/0.6/0.5，与面向系数相乘。只有完整不透明方块产生遮蔽（玻璃、树叶、台阶等不投射）；接收端按原版模型规则排除：中继器/比较器（贴合 1.26.60 世界实测）、火把族与十字模型植物（原版模型写死 `ambientocclusion: false`）不接收 AO，其余（台阶、红石粉、铁轨、压力板等）正常接收。切换即时重建网格，配置持久化。

`rule preview pistonduration <gt>`（默认 4 gt，范围 0~4，0 = 关闭）= 自绘平滑活塞臂与移动方块的动画时长（游戏刻）。

`rule preview supersample`（默认关，config 键 `shotSupersample`）= F9 透明 PNG 导出的 16× RGSS 抖动超采样：开启时黑/白底各采 16 个均匀分布于 ±3/8 物理像素的子像素偏移，float 域平均后解 straight alpha，斜边与 alpha-test 边缘更平滑；关闭时每底仅 1 帧，出图更快。两档都保留自动裁切 bbox 与活塞视觉时钟冻结，且采样数在按 F9 时锁定，截图途中切换规则不会影响当前图片。超采样不改变 mip 等级，也不影响实时预览锯齿。

**面向亮度 = 经典原版表 1.0 / 0.5 / 0.8 / 0.6，实测校准**（2027-01-02 截图逐像素反算）：方块预览的缓存顶点色里引擎已烘焙经典面向表（实测顶 1.0 / 南北 0.80 / 东西 0.60），CPU 不再重复乘（此前关档会二次相乘，侧面被压到 0.66 过暗）；自写活塞臂的 shader 项实测对侧面无贡献（实体 VS shade 只吃 `N.y·w`，侧面 N.y=0 全平），因此臂由 CPU 套同一张经典表——臂与方块逐面对齐。原 `directionlight` 开关因两档实测观感完全一致已于 v13 移除（config 键与 `rule preview directionlight` 均删除，旧 config 里残留的键会被忽略）。

## 预览快捷键

在结构方块界面（小窗口）与 F10 全屏预览中可用；焦点在文本输入框（如结构名称）时自动忽略：

| 键 | 效果 |
|---|---|
| `1` / `2` / `3` / `4` | 正交预设视角：南 / 东 / 北 / 西；**再按同键翻到该轴对侧**（南↔北、东↔西） |
| `5` / `6` | 俯视 / 仰视；再按同键互翻（俯↔仰） |
| `0` | 回默认等轴测视角（yaw 215 / pitch 30）；再按无动作。所有预设键（0~6）只对齐角度，**不改动当前滚轮缩放** |
| `F` | 旋转 90°（绕竖轴步进，连按 4 次回原位）；落在南/东/北/西且俯仰为 0 时认领该预设 |
| 鼠标拖拽旋转 | 手动旋转后预设态自动解除（同 Blender 旋转后变"用户视角"） |

语义对齐 Blender 视角键：视角键 = 绝对对齐到轴；同键重复 = 翻到同轴对侧（对应 Blender 的 Numpad7 按两次 = 顶视图→底视图）；`F` = 相对步进旋转。

视角为临时状态，不写入 `config.json`；退出编辑器是否复位仍由 `rule preview resetview` 决定。预设与 `F` 切换带 150ms 缓动过渡动画（ease-out），途中拖拽或按新键立即接管。日志关键字 `[ViewHotkey]`。

## 目录

| 路径 | 说明 |
|---|---|
| `src/mod/PistonArmPreview.cpp/.h` | 自绘活塞臂几何与贴图、视觉时钟/每活塞时间线、MB 批渲染与缓存 |
| `src/mod/MaxPreview.cpp/.h` | 结构预览构建（8³ 区块 quad 缓存）、BE 缺席补画、渲染层序、draw 性能采样 |
| `src/mod/PreviewCommon.h`、`PreviewLight.inc` | 公共工具、方向向量、哈希、光照表 |
| `src/mod/SilenceManager.cpp/.h` | 配置读写与迁移、静默加载修复、全服本地化播报 |
| `src/mod/Commands.cpp/.h`、`Localization.h` | 命令注册与中英回执 |
| `src/mod/preview/` | 预览相关 hook 与截图捕获 |
| `scripts/release.ps1` | 构建 / 一致性校验 / 可选部署与打包 |
| `.github/` | Issue 与 PR 模板 |
