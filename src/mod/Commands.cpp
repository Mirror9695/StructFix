#include "mod/Commands.h"
#include "mod/Localization.h"
#include "mod/SilenceManager.h"
#include "mod/MaxPreview.h"
#include "mod/PistonArmPreview.h"
#include "mod/preview/ShotCapture.h"

#include <fmt/format.h>

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"

#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/dimension/Dimension.h"

namespace structfix {

// Required game-tick (<gt>) parameters: query is unified into /structfix status.
struct StructFixGtIntParams   { int   gt; };
struct StructFixGtFloatParams { float gt; };

namespace {

template <class Zh, class En>
void reply(::CommandOrigin const& origin, ::CommandOutput& output, Zh const& zh, En const& en) {
    output.success(fmt::format("[StructFix] {}", loc::tr(origin.getLocaleCode(), zh, en)));
}

// Silent-load notices are suppressed when rule feedback is false; status and
// rule replies always reach the executor.
template <class Zh, class En>
void replyGated(::CommandOrigin const& origin, ::CommandOutput& output, Zh const& zh, En const& en) {
    if (!SilenceManager::getInstance().feedbackEnabled()) {
        return;
    }
    reply(origin, output, zh, en);
}

void reportComparatorTicks(::CommandOrigin const& origin, ::CommandOutput& output, int gt) {
    SilenceManager::getInstance().setFreezeTicks(gt);
    reply(origin, output,
          fmt::format("比较器冻结窗口：{} gt", SilenceManager::getInstance().freezeTicks()),
          fmt::format("Comparator ticks: {} gt", SilenceManager::getInstance().freezeTicks()));
}

void reportObserverTicks(::CommandOrigin const& origin, ::CommandOutput& output, int gt) {
    SilenceManager::getInstance().setObserverTicks(gt);
    reply(origin, output,
          fmt::format("侦测器静默窗口：{} gt", SilenceManager::getInstance().observerTicks()),
          fmt::format("Observer ticks: {} gt", SilenceManager::getInstance().observerTicks()));
}

void handleWaterlog(::CommandOrigin const& origin, ::CommandOutput& output, bool enable) {
    SilenceManager::getInstance().setWaterlog(enable);
    reply(origin, output, enable ? "残留水清理：开" : "残留水清理：关",
          enable ? "Water cleanup: true" : "Water cleanup: false");
}

void handleConstructs(::CommandOrigin const& origin, ::CommandOutput& output, bool enable) {
    SilenceManager::getInstance().setConstructs(enable);
    reply(origin, output, enable ? "结构生成拦截：开" : "结构生成拦截：关",
          enable ? "Spawn blocking: true" : "Spawn blocking: false");
}

void handleFilter(::CommandOrigin const& origin, ::CommandOutput& output, bool enable) {
    SilenceManager::getInstance().setFilterEnabled(enable);
    replyGated(origin, output, enable ? "结构加载修复：开" : "结构加载修复：关",
               enable ? "Structure fixes: true" : "Structure fixes: false");
}

std::string dimensionName(int dim, bool chinese) {
    switch (dim) {
    case 0:  return chinese ? "主世界" : "Overworld";
    case -1: return chinese ? "下界" : "Nether";
    case 1:  return chinese ? "末地" : "End";
    default: return (chinese ? "维度 " : "dimension ") + std::to_string(dim);
    }
}

void handleObmuteToggle(::CommandOrigin const& origin, ::CommandOutput& output, bool enable) {
    auto&      sm = SilenceManager::getInstance();
    ::BlockPos const p = origin.getBlockPosition();
    int dim = 0;
    if (auto* dimension = origin.getDimension()) {
        dim = static_cast<int>(dimension->getDimensionId());
    }
    auto const scope = [&] {
        if (!enable) return SilenceManager::ObserverMuteScope::Off;
        if (sm.observerMuteRule() == SilenceManager::ObserverMuteRule::World) {
            return SilenceManager::ObserverMuteScope::World;
        }
        return SilenceManager::ObserverMuteScope::Chunk;
    }();
    int const chunkX = p.x >> 4;
    int const chunkZ = p.z >> 4;
    // Global notice carries scope + coordinates so other players have a reference frame;
    // keep the executor's direct reply independent of the feedback toggle.
    std::string const noteZh = scope == SilenceManager::ObserverMuteScope::World
        ? "全世界"
        : (scope == SilenceManager::ObserverMuteScope::Chunk
               ? dimensionName(dim, true) + " 区块 " + std::to_string(chunkX) + "," + std::to_string(chunkZ)
               : std::string{});
    std::string const noteEn = scope == SilenceManager::ObserverMuteScope::World
        ? "world"
        : (scope == SilenceManager::ObserverMuteScope::Chunk
               ? dimensionName(dim, false) + " chunk " + std::to_string(chunkX) + "," + std::to_string(chunkZ)
               : std::string{});
    sm.setObserverMute(scope, dim, chunkX, chunkZ, origin.getName(), noteZh, noteEn);
    replyGated(origin, output,
               scope == SilenceManager::ObserverMuteScope::Off ? "侦测器屏蔽：关" : "侦测器屏蔽：开",
               scope == SilenceManager::ObserverMuteScope::Off ? "Observer mute: false" : "Observer mute: true");
}

void handleFeedback(::CommandOrigin const& origin, ::CommandOutput& output, bool enable) {
    SilenceManager::getInstance().setFeedbackEnabled(enable);
    reply(origin, output, enable ? "发送反馈：开" : "发送反馈：关",
          enable ? "Send feedback: true" : "Send feedback: false");
}

void handleObmuteRule(::CommandOrigin const& origin, ::CommandOutput& output, SilenceManager::ObserverMuteRule rule) {
    auto& sm = SilenceManager::getInstance();
    sm.setObserverMuteRule(rule);
    // If the mute is already active, apply the new rule immediately at the command origin.
    if (sm.observerMuteActive()) {
        handleObmuteToggle(origin, output, true);
    }
    bool const world = rule == SilenceManager::ObserverMuteRule::World;
    reply(origin, output, world ? "屏蔽默认范围：全世界" : "屏蔽默认范围：当前区块",
          world ? "Mute scope: world" : "Mute scope: chunk");
}

void printStatus(::CommandOrigin const& origin, ::CommandOutput& output) {
    auto& sm = SilenceManager::getInstance();
    auto const onOffZh = [](bool value) { return value ? "开" : "关"; };
    auto const onOffEn = [](bool value) { return value ? "true" : "false"; };
    bool const worldRule = sm.observerMuteRule() == SilenceManager::ObserverMuteRule::World;
    reply(origin, output, fmt::format(
                "结构加载修复：{} | 残留水清理：{} | 结构生成拦截：{} | 侦测器静默窗口：{} gt | 比较器冻结窗口：{} gt\n"
                "侦测器屏蔽：{} | 屏蔽默认范围：{} | 发送反馈：{}\n"
                "自写预览：{} | F10 边界盒：{} | 退出重置视角：{} | 活塞动画时长：{} gt | 平滑光照：{} | 截图16x超采样：{}",
                onOffZh(sm.filterEnabled()),
                onOffZh(sm.waterlogEnabled()),
                onOffZh(sm.constructsBlocked()),
                sm.observerTicks(),
                sm.freezeTicks(),
                onOffZh(sm.observerMuteActive()),
                worldRule ? "全世界" : "当前区块",
                onOffZh(sm.feedbackEnabled()),
                onOffZh(::structfix::max_preview::previewEnabled()),
                onOffZh(::structfix::max_preview::bboxInF10()),
                onOffZh(::structfix::max_preview::resetViewOnExit()),
                ::structfix::max_preview::pistonAnimDuration(),
                onOffZh(::structfix::max_preview::smoothLight()),
                onOffZh(::structfix::max_preview::shotSupersample())
            ),
            fmt::format(
                "Structure fixes: {} | Water cleanup: {} | Spawn blocking: {} | Observer ticks: {} gt | Comparator ticks: {} gt\n"
                "Observer mute: {} | Mute scope: {} | Send feedback: {}\n"
                "Self-drawn preview: {} | F10 bbox: {} | Reset view on exit: {} | Piston duration: {} gt | Smooth lighting: {} | Shot 16x supersample: {}",
                onOffEn(sm.filterEnabled()),
                onOffEn(sm.waterlogEnabled()),
                onOffEn(sm.constructsBlocked()),
                sm.observerTicks(),
                sm.freezeTicks(),
                onOffEn(sm.observerMuteActive()),
                worldRule ? "world" : "chunk",
                onOffEn(sm.feedbackEnabled()),
                onOffEn(::structfix::max_preview::previewEnabled()),
                onOffEn(::structfix::max_preview::bboxInF10()),
                onOffEn(::structfix::max_preview::resetViewOnExit()),
                ::structfix::max_preview::pistonAnimDuration(),
                onOffEn(::structfix::max_preview::smoothLight()),
                onOffEn(::structfix::max_preview::shotSupersample())
            ));
}

} // namespace

void registerCommand() {
    auto& cmd = ::ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "structfix", "StructFix structure-load fixes", ::CommandPermissionLevel::Any
    );

    // status is the single state query entry; every other overload only sets a value.
    cmd.overload().text("status").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { printStatus(origin, output); }
    );
    cmd.overload().text("on").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleFilter(origin, output, true); }
    );
    cmd.overload().text("off").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleFilter(origin, output, false); }
    );

    // All persistent rule configuration lives under /structfix rule.
    cmd.overload<StructFixGtIntParams>()
        .text("rule").text("load").text("observer").required("gt")
        .execute([](::CommandOrigin const& origin, ::CommandOutput& output, StructFixGtIntParams const& param) {
            reportObserverTicks(origin, output, param.gt);
        });
    cmd.overload<StructFixGtIntParams>()
        .text("rule").text("load").text("comparator").required("gt")
        .execute([](::CommandOrigin const& origin, ::CommandOutput& output, StructFixGtIntParams const& param) {
            reportComparatorTicks(origin, output, param.gt);
        });
    cmd.overload().text("rule").text("load").text("waterclean").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleWaterlog(origin, output, true); }
    );
    cmd.overload().text("rule").text("load").text("waterclean").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleWaterlog(origin, output, false); }
    );
    cmd.overload().text("rule").text("load").text("blockspawn").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleConstructs(origin, output, true); }
    );
    cmd.overload().text("rule").text("load").text("blockspawn").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleConstructs(origin, output, false); }
    );
    cmd.overload().text("rule").text("obmute").text("world").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            handleObmuteRule(origin, output, SilenceManager::ObserverMuteRule::World);
        }
    );
    cmd.overload().text("rule").text("obmute").text("chunk").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            handleObmuteRule(origin, output, SilenceManager::ObserverMuteRule::Chunk);
        }
    );
    cmd.overload().text("rule").text("feedback").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleFeedback(origin, output, true); }
    );
    cmd.overload().text("rule").text("feedback").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleFeedback(origin, output, false); }
    );
    cmd.overload().text("obmute").text("on").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleObmuteToggle(origin, output, true); }
    );
    cmd.overload().text("obmute").text("off").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) { handleObmuteToggle(origin, output, false); }
    );
    cmd.overload().text("rule").text("preview").text("bboxf10").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setBboxInF10(true);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "F10 边界盒：开", "F10 bbox: true");
        }
    );
    cmd.overload().text("rule").text("preview").text("bboxf10").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setBboxInF10(false);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "F10 边界盒：关", "F10 bbox: false");
        }
    );
    cmd.overload().text("rule").text("preview").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setPreviewEnabled(true);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "自写预览：开", "Self-drawn preview: true");
        }
    );
    cmd.overload().text("rule").text("preview").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setPreviewEnabled(false);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "自写预览：关", "Self-drawn preview: false");
        }
    );
    cmd.overload().text("rule").text("preview").text("resetview").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setResetViewOnExit(true);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "退出重置视角：开", "Reset view on exit: true");
        }
    );
    cmd.overload().text("rule").text("preview").text("resetview").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setResetViewOnExit(false);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "退出重置视角：关", "Reset view on exit: false");
        }
    );
    // Smooth piston animation duration: `.required("gt")` is an argument label,
    // not a literal keyword, so a float 0..4 is accepted.
    cmd.overload<StructFixGtFloatParams>()
        .text("rule").text("preview").text("pistonduration").required("gt")
        .execute([](::CommandOrigin const& origin, ::CommandOutput& output, StructFixGtFloatParams const& param) {
            ::structfix::max_preview::setPistonAnimDuration(param.gt);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output,
                  fmt::format("活塞动画时长：{} gt", ::structfix::max_preview::pistonAnimDuration()),
                  fmt::format("Piston duration: {} gt", ::structfix::max_preview::pistonAnimDuration()));
        });
    // Per-vertex ambient occlusion ("smooth lighting") for the static mesh.
    cmd.overload().text("rule").text("preview").text("smoothlight").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setSmoothLight(true);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "平滑光照：开", "Smooth lighting: true");
        }
    );
    cmd.overload().text("rule").text("preview").text("smoothlight").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setSmoothLight(false);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "平滑光照：关", "Smooth lighting: false");
        }
    );
    // F9 screenshot 16x RGSS jitter supersampling (off = fast two-frame matting).
    cmd.overload().text("rule").text("preview").text("supersample").text("true").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setShotSupersample(true);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "截图16x超采样：开（F9 采 16x RGSS）", "Shot 16x supersample: true");
        }
    );
    cmd.overload().text("rule").text("preview").text("supersample").text("false").execute(
        [](::CommandOrigin const& origin, ::CommandOutput& output) {
            ::structfix::max_preview::setShotSupersample(false);
            ::structfix::SilenceManager::getInstance().saveConfig();
            reply(origin, output, "截图16x超采样：关（F9 单采样差分）", "Shot 16x supersample: false");
        }
    );
}

} // namespace structfix
