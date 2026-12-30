// ===========================================================================
//  StructFix preview — entity lighting: rules that MUST NOT be broken
//  (docs only; kept next to MaxPreview.cpp / PreviewHooks.cpp)
// ===========================================================================
//
// History that produced these rules (v25 → v8.4), do not re-learn it the hard
// way:
//
// 1) TILE_LIGHT_COLOR.rgb is SHARED by three kinds of shaders.
//      * vanilla Entity VS:      OUT_SHADE = colour * shade * rgb   ← rgb is a COLOUR multiplier
//      * block-entity / actor VS variants: same idea (rgb tint)
//      * our F10 twin (v20 route): reads rgb as the light DIRECTION L  ← rgb is a VECTOR
//    Writing a direction vector (e.g. (0,-0.87,0.5)) into rgb compresses the
//    red/green channels of every vanilla draw → entities turn dark BLUE-BLACK
//    (the v27 / v8 / v8.2 regression).  Not writing it means the F10 twin gets
//    the engine tile-light colour (0.988,0.988,0.988) as "direction" → diagonal
//    light that looks UPSIDE-DOWN (v8.1).
//
// 2) Therefore the routes are split (v8.4, user-confirmed stable):
//      * WINDOW mode (small window / AfterUi, world draws while the editor is
//        open): NEVER write a direction into rgb.  rgb stays the
//        engine's original tile-light colour; only `w = -1` and
//        `TILE_LIGHT_INTENSITY.x = 0` are written.  The window twin uses the
//        vanilla-style term: L = (0, w < 0 ? -1 : 1, 0) → shade = 0.45 - 0.1Nx²
//        + 0.1Nz² + 0.35*OverlayColor.w + 0.275*(1 + N.y*w).  Stable; no
//        per-entity model-up light; no flip.  (Small-window light direction is
//        a deliberate compromise — do not "fix" it without re-reading this.)
//      * F10 FULL-SCREEN (g_open): write L = world +Y expressed in the preview
//        shading space into `TileLightColor.xyz` (`w = -1`), F10 twin reads
//        xyz as the direction.  PSO table: `useF10Table = g_open` only.
//
// 3) `TILE_LIGHT_INTENSITY.x` must be forced to 0 for as long as the preview is
//    active (written in `writeF10TileLightW`, restored in `clearF10TileLightCache`).
//    The vanilla VS term 0.275*(1 + N.y*w) is multiplied by it, so even a draw
//    that misses both twin tables and runs the vanilla Entity VS gets flat
//    lighting instead of the screen-aligned upside-down light.  The custom twin
//    VS ignores it, so hits are unaffected.  This safeguard was LOST once when
//    MaxPreview.cpp was reverted to the v4 base for v7 — never drop it again.
//
// 4) Orientation vectors used by the F10 route:
//      L = normalize(g_f10Model[1][0]/|scaleX|, g_f10Model[1][1]/|scaleX|,
//                    g_f10Model[1][2]/|scaleZ|)
//    See `writeF10TileLightW`.  If the model vector is degenerate the fallback
//    must be world +Y (0,1,0) — never (0,-1,0) (that is the upside-down light).
//
// 5) PSO table selection (PreviewHooks.cpp, `doSetPipelineState`):
//      * F10 full-screen  → `g_patchedPSOF10` (L from rgb/xyz)
//      * everything else  → `g_patchedPSO`    (window twin, vanilla-style w term)
//    `useF10Table = g_open` only (v12.11: the old `takeover` switch was removed;
//    the window table is used everywhere outside F10, which was verified safe).
//    Missed entity PSOs (vsLen 7820 skinned / 6756 noskin) are rebuilt on demand
//    by `tryBuildEntityTwinOnDemand(pso, f10Mode)`.
//
// 6) `TileLightColor.w`: -1 while a preview pass is active,
//    restored (+1) by `clearF10TileLightCache`.  Both custom VS variants test
//    `TileLightColor.w < 0` to detect "preview active"; the engine resets the
//    slot to w=+1 before its own passes, so the value must be re-asserted by
//    our hook each time (`writeF10TileLightW` runs after `setEntityConstants`).
//
// 7) Custom VS bytes: `_probe/custom_entity_vs.hlsl` compiled with dxc -T vs_6_5
//    into 4 variants (win/f10 × noskin/skin) → `src/mod/custom_entity_vs_bytes.h`.
//    If you change the HLSL you MUST regenerate that header and rebuild.
//
// 8) SKINNED normals (v0.5.3-v18.2, do not regress): a posed bone matrix
//    (armor-stand limbs) is a general affine that can carry non-uniform
//    scale/shear, so transforming the normal with its raw 3x3 bends the
//    normal off-axis -> the limb's lit side flips dark.  BOTH the F10 and the
//    window SKINNED paths must extract the rotation (Gram-Schmidt on the bone
//    columns: r0=normalize(b0); r1=normalize(b1-r0*dot(r0,b1));
//    r2=cross(r0,r1); bn = N.x*r0 + N.y*r1 + N.z*r2) before u_model.  v12 only
//    did this for F10; the window twin kept the raw transform and lit
//    posed armor-stand arms the wrong way occasionally (the only SKINNED
//    preview actor; non-skinned entities have unit bones and never flash).
//    The window light formula itself (N.y*w, L=(0,w<0?-1:1,0)) stays unchanged.
//
// 9) Small-window translucent geometry (do not retry blindly): the window
//    preview is drawn straight over the world frame with no own backdrop, so
//    translucent preview geometry (glass etc.) lets the world behind show
//    through.  v18 tried `fillRectangle` in the window pass to paint an
//    opaque backdrop - it did NOT work: the fill is batched AFTER the 3D
//    preview draws in the same UI batch.  F10 is the path that hides the
//    world correctly: it skips LevelRenderer::renderLevel while g_open
//    (WorldRenderSkipHook, PreviewHooks.cpp; gate is g_open ONLY - the window
//    never calls renderLevel during g_inPreviewPass).  Resource-pack UI
//    darkening cannot fix it either: the bleed is in the 3D preview
//    compositing layer, not in the UI background.
// ===========================================================================
