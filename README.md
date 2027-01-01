# StructFix

面向 **Minecraft Bedrock 1.26.60.05 + LeviLamina 26.60.14（Windows x64）** 的纯客户端模组：修复结构方块加载问题，并在结构方块界面与 F10 全屏预览中提供自绘预览渲染（平滑活塞臂 / 移动方块、方向光开关、8³ 区块 quad 缓存）。

- 版本：`0.1.1`（`VERSION` 为唯一版本权威）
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
/structfix rule preview directionlight <true|false>
```

`rule feedback false` 抑制全服播报与 `on/off`、`obmute on/off` 回执；`status` 与 `rule` 回执始终可见。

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
