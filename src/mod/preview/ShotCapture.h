#pragma once

#include <string>

namespace structfix::max_preview {

// v0.5.3: F9 transparent PNG screenshot (F10 full-screen preview only).
//
// Two-frame matting state machine:
//   phase 0 = idle (normal black F10 backdrop)
//   phase 1 = F10 frames drawn over an opaque BLACK backdrop (steady hold)
//   phase 2 = F10 frames drawn over an opaque WHITE backdrop (steady hold, feedback)
//   phase 3 = fade-out from white back to black (smoothstep over 160 ms)
// Both steady frames are read back from the swapchain backbuffer in Present();
// the PNG alpha is solved per pixel from the two backgrounds:
//   C_black = c*a            (model over black)
//   C_white = c*a + (1-a)    (model over white)
//   a = 1 - (C_white - C_black),  c = C_black / a
// so the output is straight-alpha RGBA with no chroma-keying.

int   shotPhase();                 // 0 idle, 1 black hold, 2 white hold, 3 fade-out
float shotBackdropLevel();         // 0..1 backdrop grey level for the current phase
bool shotActive();                 // phase != 0: freeze input, suppress gizmo/bbox
bool shotResizeActive();           // true during swapchain resize / short settle cooldown
void requestShot();                // F9: idle -> phase 1
void noteShotFrameRendered(int phase); // called by drawOverlayImpl after the backdrop draw
void shotTrace(std::string const& msg); // diagnostics into [StructFix][shot] (always logged)
void cancelShot(char const* reason);
void tickShot();                   // call once per preview frame: timeout guard
void installShotCaptureHooks();    // dxgi factory / swapchain / Present hooks
void uninstallShotCaptureHooks();  // remove window message hook before DLL unload

// Feedback from the D3D12 hooks in PreviewHooks.cpp.
void noteD3D12Device(void* device);
void noteD3D12CommandQueue(void* queue, int type);
void noteExecuteCommandLists(void* queue);
// v0.5.3-v19.4.37: read back min(len, maxSrcSize) bytes from a GPU buffer at
// destVA (the 6164 vertex buffer probe).  Creates a READBACK buffer, records a
// CopyBufferRegion on a temporary command list, and executes it on the
// captured DIRECT queue; on success copies the bytes into `out`.
bool readBackGpuBytes(unsigned long long destVA, unsigned maxSrcSize, unsigned len,
                      void* out, unsigned long long* outVa = nullptr, unsigned* outSize = nullptr);

} // namespace structfix::max_preview
