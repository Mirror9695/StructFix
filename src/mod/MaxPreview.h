#pragma once

#include <string>

namespace structfix::max_preview {

// Registers the self-written structure preview: preview snapshot hook, F10
// toggle key, mouse rotation/zoom handler and the overlay renderer.
//
// Rendering routes:
//   - Small window : drawn inside the vanilla structure preview window through
//                    StructureVolumeRenderer::$render (window rectangle =
//                    owner control mCachedPosition + mSize).
//   - F10 full-screen : BeforeUIRenderEvent cancels the editor UI and draws
//                    full-screen.
void initialize();

// Called by the BlockChangedEvent listener for every block change; marks
// the preview dirty only when the position lies inside the previewed box.
void noteBlockChanged(int x, int y, int z);

// Also draw the bounding-box wireframe in F10 full-screen (default OFF):
// /structfix rule preview bboxf10 true|false.
void setBboxInF10(bool on);
bool bboxInF10();

// Runtime switch for the self-drawn preview (/structfix rule preview
// true|false, default ON).  OFF hands the preview window back to the vanilla
// StructureVolumeRenderer; F10 and mouse preview controls are ignored.
void setPreviewEnabled(bool on);
bool previewEnabled();

// Reset the preview camera (yaw 215 / pitch 30 / zoom 1) whenever the
// structure editor screen is left (/structfix rule preview resetview true|false,
// default ON, runtime switch only).
void setResetViewOnExit(bool on);
bool resetViewOnExit();

// Internal diagnostic helper for active preview benchmark windows
// (clamped 1..10s); no user-facing command in release builds.
int requestBench(int seconds);

} // namespace structfix::max_preview
