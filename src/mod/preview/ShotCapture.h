#pragma once

#include <string>

namespace structfix::max_preview {

// v0.5.3: F9 transparent PNG screenshot (F10 full-screen preview only).
//
// Optional jitter supersampling + two-frame difference matting:
//   phase 0 = idle (normal black F10 backdrop)
//   phase 1 = F10 frames drawn over an opaque BLACK backdrop (1 or 16 views)
//   phase 2 = F10 frames drawn over an opaque WHITE backdrop (same views)
//   phase 3 = fade-out from white back to black
// With shotSupersample() off (default), one frame per backdrop is read back and
// straight alpha is solved directly (C_black = c*a, C_white = c*a + (1-a)).
// With shotSupersample() on, 16 sub-physical-pixel offsets on a uniform 4x4
// grid are jittered on the model centre per backdrop; samples are averaged in
// float working space before solving alpha for 16x coverage antialiasing.
// Either way the result is auto-cropped to the content bounding box.
// The sample count is latched at F9 so toggling mid-shot cannot desync pairs.
//
// The tiled-capture path (kShotTileGrid > 1) is kept intact as a tested
// alternative: it renders at grid*zoom and stitches grid*grid backbuffer-sized
// quadrants into a (grid*w, grid*h) canvas before downsampling.  See
// ShotCapture.cpp's kShotTileGrid comment for the shift formula and the two
// hard-won synchronisation red lines before enabling it.

struct ShotRenderState {
    int   tileIndex; // 0..kShotTileCount-1 row-major quadrant, -1 when idle
    float jitterX;   // PHYSICAL-pixel RGSS offset (0 when supersampling off)
    float jitterY;
};

int            shotPhase();           // 0 idle, 1 black hold, 2 white hold, 3 fade-out
float          shotBackdropLevel();   // 0..1 backdrop grey level for the current phase
bool           shotActive();          // phase != 0: freeze input, suppress gizmo/bbox
bool           shotSupersample();     // F9 16x RGSS jitter supersampling (default false)
void           setShotSupersample(bool on);
int            shotTileGrid();        // 1 = no tiled zoom; 2 = tested 2x tile alternative
ShotRenderState shotRenderState();    // tile index + sub-pixel jitter for current draw frame
bool shotResizeActive();           // true during swapchain resize / short settle cooldown
void requestShot();                // F9: idle -> phase 1
void requestCancelShot();          // F9 during an active capture: cancel next frame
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
