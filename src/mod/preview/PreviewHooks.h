#pragma once

namespace structfix::max_preview {

// D3D12 twin-PSO / entity-VS patch pipeline (own translation unit).
//   installGraphicsHooks(): called once from the mod's initialize().
//   psoSwappedCount() / psoMissCount() / dumpPsoUseStats(): stats for the
//   overlay-close log in MaxPreview.cpp.
void installGraphicsHooks();
int  psoSwappedCount();
int  psoMissCount();
void dumpPsoUseStats();

} // namespace structfix::max_preview
