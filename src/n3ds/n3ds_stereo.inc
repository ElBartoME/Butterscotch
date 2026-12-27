// ===[ Stereoscopic 3D ]===
//
// With the 3D option on and the slider up, far layers sit behind the screen: the room backgrounds and the parallax
// backdrop (oBackground, depth 1000) all the way, the background tiles and objects (depth 50..999: AM2R's back tiles
// at 100..200, the water and lava backdrops) half as far. Everything nearer, Samus, the terrain (tiles at -100), the
// HUD and menus, stays on the screen's plane.
//
// The game's code and the renderer run once a frame. The drawing layer (n3ds_gfx.c) keeps the frame's quads in a list
// and writes that list out twice: as recorded for the left eye, and for the right eye with the far layers shifted and
// the render targets replaced by their right-eye ones (N3DSEye_*). A surface gets a right-eye copy only when the two
// eyes' pixels differ; the list is where that is decided.
//
// 3D is off (and costs nothing) with the option off, the slider down or on the pause screen (the game's picture is on
// the bottom screen). Without VRAM for a right-eye copy the surface is shown flat; the copies are given back as soon
// as a frame is not in 3D.

#define N3DS_STEREO_CALL_DRAW 1u
#define N3DS_STEREO_CALL_CLEAR 2u
#define N3DS_STEREO_CALL_COPY 4u
#define N3DS_STEREO_VRAM_MARGIN (512u * 1024u) // VRAM left for the game's own surfaces after a right-eye copy

static struct {
    N3DSRenderer* renderer;
    // Settings (cheats.ini / the Display page).
    bool enabled;
    int32_t farDepth;
    int32_t midDepth;
    float maxShift; // per eye, in the view target's pixels, at the slider's top
    // This frame.
    bool wanted;    // 3D for the frame about to open (set before the step)
    float shift;    // per eye, this frame
    bool listFrame; // this frame is drawn for both eyes
    int32_t viewTarget; // the target bound as the view's drawing started (shifts apply to drawing into it only)
    bool shownLastFrame;
    uint32_t loggedFailures;
    uint32_t flatSurfaces; // this frame: surfaces shown flat for want of VRAM
} gStereo = {
    .enabled = false,
    .farDepth = 1000,
    .midDepth = 50,
    .maxShift = 5.0f,
    .viewTarget = INT32_MIN,
};

// How far back what is being drawn now goes: 1 far, 0.5 half way, 0 on the screen.
static float N3DSStereo_factor(const N3DSRenderer* renderer) {
    const Renderer* base = &renderer->base;
    if (!base->stereoDepthValid || renderer->currentTargetSurface != gStereo.viewTarget) return 0.0f;
    if (base->stereoDepth >= gStereo.farDepth) return 1.0f;
    if (base->stereoDepth >= gStereo.midDepth) return 0.5f;
    return 0.0f;
}

// ---[ Hidden views ]---
//
// A view drawn into a surface whose pixels nothing has read for a while (AM2R 1.5's view 0, drawn into the
// application surface while the game shows its widescreen surface) is drawn for nothing. Its Draw events still run
// (some of the game's logic lives in them), but their drawing into that surface is dropped. Drawing into other
// surfaces from those events still happens. Once something reads the surface again, the view is drawn again from the
// next frame on.
#define N3DS_HIDDEN_VIEW_FRAMES 30u

static struct {
    bool inView;
    bool viewHidden;
    int32_t viewTarget;
    uint32_t dropped;     // this frame
    uint32_t lastDropped; // the last frame's
    uint32_t frame;
} gHidden;

static void N3DSHidden_noteRead(Renderer* base, int32_t surfaceID) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    N3DSSurface* surface = N3DSRenderer_getSurface(renderer, surfaceID);
    if (surface != NULL) surface->lastReadFrame = renderer->frameSequence;
}

static bool N3DSHidden_dropDraw(Renderer* base, uint32_t flags) {
    // The clear of the frame's first target (Runner_drawViews, before any view) when that is a hidden view's surface:
    // AM2R 1.5 clears its application surface every frame and never shows it.
    if (!gHidden.inView && (flags & N3DS_STEREO_CALL_CLEAR) != 0) {
        N3DSRenderer* renderer = (N3DSRenderer*) base;
        N3DSSurface* surface = N3DSRenderer_getSurface(renderer, renderer->currentTargetSurface);
        Runner* runner = base->runner;
        bool autoDrawn = runner != NULL && runner->usingAppSurface && runner->appSurfaceAutoDraw &&
            renderer->currentTargetSurface == runner->applicationSurfaceId;
        if (surface != NULL && !autoDrawn && !renderer->hostOnBottom &&
            renderer->frameSequence - surface->lastReadFrame > N3DS_HIDDEN_VIEW_FRAMES &&
            renderer->frameSequence - surface->lastViewFrame <= 1u) {
            gHidden.dropped++;
            return true;
        }
        return false;
    }
    if (!gHidden.inView || !gHidden.viewHidden || (flags & N3DS_STEREO_CALL_COPY) != 0) return false;
    if (((N3DSRenderer*) base)->currentTargetSurface != gHidden.viewTarget) return false;
    gHidden.dropped++;
    return true;
}

static void N3DSStereo_beginView(Renderer* base) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    gStereo.viewTarget = renderer->currentTargetSurface;
    if (gHidden.frame != renderer->frameSequence) {
        gHidden.frame = renderer->frameSequence;
        gHidden.lastDropped = gHidden.dropped;
        gHidden.dropped = 0;
    }
    gHidden.inView = true;
    gHidden.viewTarget = renderer->currentTargetSurface;
    gHidden.viewHidden = false;
    N3DSSurface* surface = N3DSRenderer_getSurface(renderer, renderer->currentTargetSurface);
    Runner* runner = base->runner;
    bool autoDrawn = runner != NULL && runner->usingAppSurface && runner->appSurfaceAutoDraw &&
        renderer->currentTargetSurface == runner->applicationSurfaceId;
    // Only a view drawn every frame and never shown: one that comes back after a pause (AM2R's widescreen view after
    // the pause screen) is drawn on its first frame, or its surface would show the picture from before.
    if (surface != NULL && !autoDrawn && !renderer->hostOnBottom &&
        renderer->frameSequence - surface->lastReadFrame > N3DS_HIDDEN_VIEW_FRAMES &&
        renderer->frameSequence - surface->lastViewFrame <= 1u) {
        gHidden.viewHidden = true;
    }
    if (surface != NULL) surface->lastViewFrame = renderer->frameSequence;
}

static void N3DSStereo_releaseRight(N3DSRenderer* renderer, N3DSSurface* surface) {
    if (surface->rightTarget != NULL || surface->rightTexture.data != NULL) {
        // Freed after the frame, as the surfaces' own textures (the GPU may still read it).
        N3DSDeferredSurfaceFree pending = { .target = surface->rightTarget, .texture = surface->rightTexture, .frame = renderer->frameSequence };
        arrput(renderer->deferredSurfaceFrees, pending);
    }
    surface->rightTarget = NULL;
    memset(&surface->rightTexture, 0, sizeof(surface->rightTexture));
    surface->rightValid = false;
}

static void N3DSStereo_releaseAllRight(N3DSRenderer* renderer) {
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) N3DSStereo_releaseRight(renderer, &renderer->surfaces[i]);
}

// A surface's pixels are about to be replaced from the CPU, by ones both eyes share.
static void N3DSStereo_invalidateSurface(Renderer* base, int32_t surfaceID) {
    N3DSSurface* surface = N3DSRenderer_getSurface((N3DSRenderer*) base, surfaceID);
    if (surface == NULL) return;
    N3DSRenderer_gpuSync();
    N3DSGfx_submit();
    N3DSStereo_releaseRight((N3DSRenderer*) base, surface);
}

// A texture and target for a right-eye copy (from the surface pool first: freed textures of that size wait there and
// hold VRAM).
static bool N3DSStereo_allocTextureMargin(N3DSRenderer* renderer, N3DSSurface* tmp, uint16_t w, uint16_t h, GPU_TEXCOLOR fmt, uint32_t margin) {
    if (N3DSRenderer_takePooledSurface(renderer, tmp, w, h, fmt)) return true;
    uint32_t size = (uint32_t) w * (uint32_t) h * (fmt == GPU_RGBA8 ? 4u : 2u);
    if (vramSpaceFree() < size + margin && arrlen(renderer->surfacePool) > 0) {
        N3DSRenderer_drainSurfacePool(renderer);
    }
    return vramSpaceFree() >= size + margin && N3DSRenderer_allocSurfaceTarget(renderer, tmp, w, h, fmt);
}

static bool N3DSStereo_allocTexture(N3DSRenderer* renderer, N3DSSurface* tmp, uint16_t w, uint16_t h, GPU_TEXCOLOR fmt) {
    return N3DSStereo_allocTextureMargin(renderer, tmp, w, h, fmt, N3DS_STEREO_VRAM_MARGIN);
}

// Gives a surface its right-eye texture if it has none.
static bool N3DSStereo_allocRight(N3DSRenderer* renderer, N3DSSurface* surface) {
    if (surface->rightTarget != NULL) return true;
    N3DSSurface tmp;
    memset(&tmp, 0, sizeof(tmp));
    uint16_t w = surface->texture.width, h = surface->texture.height;
    GPU_TEXCOLOR fmt = surface->texture.fmt;
    // Both eyes must look the same: a 32-bit surface gets a 32-bit copy even when that leaves little VRAM (a 16-bit
    // copy shows steps in gradients), before a 16-bit one is tried. Textures of freed surfaces wait two frames before
    // they give their VRAM back (the pause screen's big surface after unpausing): when the copy does not fit, they are
    // released at once and the copy tried again, so the picture does not go flat for those frames.
    bool got = false;
    for (int attempt = 0; attempt < 2 && !got; attempt++) {
        got = N3DSStereo_allocTexture(renderer, &tmp, w, h, fmt) ||
            N3DSStereo_allocTextureMargin(renderer, &tmp, w, h, fmt, 64u * 1024u) ||
            (fmt == GPU_RGBA8 && N3DSStereo_allocTexture(renderer, &tmp, w, h, GPU_RGBA5551));
        if (!got && (attempt > 0 || !N3DSRenderer_releaseDeferredNow(renderer))) break;
    }
    if (!got) {
        gStereo.flatSurfaces++;
        if (gStereo.loggedFailures++ < 8u) {
            logWarn("N3DS 3D: no VRAM for a right-eye copy of a %ux%u surface (%lu KB free): it is shown flat\n",
                (unsigned) w, (unsigned) h, (unsigned long) (vramSpaceFree() / 1024u));
        }
        return false;
    }
    C3D_TexSetFilter(&tmp.texture, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&tmp.texture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    surface->rightTexture = tmp.texture;
    surface->rightTarget = tmp.target;
    return true;
}

static void N3DSStereo_setShown(bool shown) {
    if (shown != gStereo.shownLastFrame) gfxSet3D(shown);
    gStereo.shownLastFrame = shown;
}

static bool N3DSStereo_lastFrameShown(void) {
    return gStereo.shownLastFrame;
}

static void N3DSStereo_swapTop(N3DSRenderer* renderer) {
    C3D_RenderTarget* top = renderer->topTarget;
    renderer->topTarget = renderer->topTargetRight;
    renderer->topTargetRight = top;
    renderer->activeSceneTarget = N3DS_SCENE_TARGET_NONE;
}

// The pause screen's frozen top frame: its right eye drawn like the left one (top target and frozen picture swapped).
static void N3DSStereo_swapFrozen(N3DSRenderer* renderer) {
    C3D_RenderTarget* top = renderer->topTarget;
    renderer->topTarget = renderer->topTargetRight;
    renderer->topTargetRight = top;
    C3D_Tex tex = renderer->frozenTop;
    renderer->frozenTop = renderer->frozenTopRight;
    renderer->frozenTopRight = tex;
    Tex3DS_SubTexture sub = renderer->frozenTopSubtex;
    renderer->frozenTopSubtex = renderer->frozenTopRightSubtex;
    renderer->frozenTopRightSubtex = sub;
    renderer->activeSceneTarget = N3DS_SCENE_TARGET_NONE;
}

static void N3DSStereo_endView(Renderer* base) {
    (void) base;
    gHidden.inView = false;
}

#include "n3ds_stereo_vtable.inc"

// One line for the debug monitor: draws dropped for hidden views, 3D on or off, surfaces shown flat, free VRAM.
void N3DSRenderer_stereoStatus(char* out, size_t size) {
    snprintf(out, size, "h%lu 3D %s f%lu v%lu", (unsigned long) gHidden.lastDropped, gStereo.shownLastFrame ? "on" : "off",
        (unsigned long) gStereo.flatSurfaces, (unsigned long) (vramSpaceFree() / 1024u));
}

#ifdef N3DS_HWTEST
static N3DSStereoVramStats gStereoVramStats = { .minFreeKb = UINT32_MAX };

void N3DSRenderer_noteStereoVram(Renderer* base) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    if (!gStereo.shownLastFrame) return;
    uint32_t freeKb = vramSpaceFree() / 1024u;
    bool low = false;
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        const N3DSSurface* sf = &renderer->surfaces[i];
        if (sf->exists && sf->rightTexture.data != NULL && sf->texture.fmt == GPU_RGBA8 && sf->rightTexture.fmt != GPU_RGBA8) low = true;
    }
    gStereoVramStats.frames++;
    gStereoVramStats.flat += gStereo.flatSurfaces > 0;
    gStereoVramStats.lowColour += low;
    if (freeKb < gStereoVramStats.minFreeKb) gStereoVramStats.minFreeKb = freeKb;
}

N3DSStereoVramStats N3DSRenderer_takeStereoVramStats(void) {
    N3DSStereoVramStats stats = gStereoVramStats;
    gStereoVramStats = (N3DSStereoVramStats) { .minFreeKb = UINT32_MAX };
    return stats;
}
#endif

#if defined(N3DS_FRAME_PROFILER) || defined(N3DS_HWTEST)
// Where the VRAM is: every live surface with its right-eye copy, the split layers, the reuse pool, what waits to be
// freed. Logged at room starts, when 3D switches on or off, and now and then (profiler builds).
void N3DSRenderer_logVramState(Renderer* base, const char* tag) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    uint32_t surfBytes = 0, rightBytes = 0, poolBytes = 0, deferredBytes = 0;
    uint32_t liveCount = 0, rightCount = 0;
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* sf = &renderer->surfaces[i];
        if (sf->exists && sf->texture.data != NULL) { surfBytes += sf->texture.size; liveCount++; }
        if (sf->rightTexture.data != NULL) { rightBytes += sf->rightTexture.size; rightCount++; }
    }
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfacePool); i++) poolBytes += renderer->surfacePool[i].texture.size;
    for (ptrdiff_t i = 0; i < arrlen(renderer->deferredSurfaceFrees); i++) deferredBytes += renderer->deferredSurfaceFrees[i].texture.size;
    logInfo("VramState[%s]: free %lu KB | surfaces %lu (%lu KB) | right copies %lu (%lu KB) | pool %d (%lu KB) | "
        "deferred %d (%lu KB) | tile chunks %lu KB | atlas %lu KB direct %lu KB | wanted %d flat %lu\n",
        tag, (unsigned long) (vramSpaceFree() / 1024u), (unsigned long) liveCount, (unsigned long) (surfBytes / 1024u),
        (unsigned long) rightCount, (unsigned long) (rightBytes / 1024u),
        (int) arrlen(renderer->surfacePool), (unsigned long) (poolBytes / 1024u),
        (int) arrlen(renderer->deferredSurfaceFrees), (unsigned long) (deferredBytes / 1024u),
        (unsigned long) (renderer->tileLayerChunkVRAMBytes / 1024u),
        (unsigned long) (renderer->residentAtlasVRAMBytes / 1024u), (unsigned long) (renderer->residentDirectAssetVRAMBytes / 1024u),
        (int) gStereo.wanted, (unsigned long) gStereo.flatSurfaces);
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* sf = &renderer->surfaces[i];
        if (!sf->exists || sf->texture.data == NULL) continue;
        logInfo("VramState[%s]:   surface %d %dx%d tex %ux%u fmt %d %lu KB%s\n", tag, (int) i, (int) sf->width, (int) sf->height,
            (unsigned) sf->texture.width, (unsigned) sf->texture.height, (int) sf->texture.fmt, (unsigned long) (sf->texture.size / 1024u),
            sf->rightTexture.data == NULL ? "" : sf->rightTexture.fmt == sf->texture.fmt ? " +right" : " +right16");
    }
}
#endif

void N3DSRenderer_stereoConfigure(bool enabled, int32_t farDepth, int32_t midDepth, float maxShift) {
    gStereo.enabled = enabled;
    gStereo.farDepth = farDepth;
    gStereo.midDepth = midDepth < farDepth ? midDepth : farDepth;
    gStereo.maxShift = maxShift < 0.0f ? 0.0f : maxShift > 20.0f ? 20.0f : maxShift;
}

bool N3DSRenderer_stereoEnabled(void) {
    return gStereo.enabled;
}

void N3DSRenderer_stereoSetEnabled(bool enabled) {
    gStereo.enabled = enabled;
}

// Before the frame's step: whether it is drawn in 3D (the option, the slider, and the game on the top screen).
void N3DSRenderer_stereoPrepare(Renderer* base, bool gameOnTop) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    float slider = N3DSInput_sliderState();
    // 3D from the first step above the slider's notch (the shift is whole pixels: at least one at the lowest step).
    gStereo.shift = gStereo.maxShift * slider;
    if (slider > 0.01f && gStereo.shift < 1.0f) gStereo.shift = 1.0f;
    gStereo.wanted = gStereo.enabled && gameOnTop && slider > 0.01f && gStereo.shift >= 0.5f && renderer != NULL && !renderer->hostOnBottom;
    // The frame may already be open with this frame's wish unknown (leaving the pause screen: the room restore of the
    // frame before touches the renderer, which opens the next frame, taken as flat since 3D wasn't wanted yet).
    // Nothing is drawn yet, so it can still be drawn for both eyes.
    if (gStereo.wanted && !gStereo.listFrame && renderer != NULL && renderer->topTargetRight != NULL && N3DSRenderer_frameIsOpen()) {
        gStereo.listFrame = true;
        N3DSGfx_setMirror(true);
        renderer->cullPad = gStereo.maxShift + 1.0f;
    }
#ifdef N3DS_FRAME_PROFILER
    {
        static bool lastWanted = false;
        static uint32_t counter = 0;
        if (renderer != NULL && (gStereo.wanted != lastWanted || (++counter % 900u) == 0u)) {
            N3DSRenderer_logVramState(base, gStereo.wanted != lastWanted ? (gStereo.wanted ? "3D on" : "3D off") : "periodic");
        }
        lastWanted = gStereo.wanted;
    }
#endif
}

// The frame opens (N3DSRenderer_frameGate): whether its list is written out for both eyes.
static void N3DSStereo_frameOpened(void) {
    N3DSRenderer* renderer = gStereo.renderer;
    gStereo.viewTarget = INT32_MIN;
    gStereo.flatSurfaces = 0;
    bool in3d = renderer != NULL && gStereo.wanted && renderer->topTargetRight != NULL;
    gStereo.listFrame = in3d;
    N3DSGfx_setMirror(in3d);
    if (renderer != NULL) {
        memset(renderer->tileCullKey, 0xFF, sizeof(renderer->tileCullKey)); // the culling margin may have changed
        renderer->cullPad = in3d ? gStereo.maxShift + 1.0f : 0.0f;
        // Without 3D nothing keeps the right-eye copies up to date.
        if (!in3d) N3DSStereo_releaseAllRight(renderer);
    }
}

// ---[ The right eye from the drawing list (n3ds_gfx.c) ]---

int N3DSEye_shift(void) {
    float factor = N3DSStereo_factor(gStereo.renderer);
    return factor > 0.0f ? (int) floorf(gStereo.shift * factor + 0.5f) : 0;
}

static N3DSSurface* N3DSEye_surface(const C3D_RenderTarget* left) {
    N3DSRenderer* renderer = gStereo.renderer;
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        if (renderer->surfaces[i].exists && renderer->surfaces[i].target == left) return &renderer->surfaces[i];
    }
    return NULL;
}

C3D_RenderTarget* N3DSEye_target(const C3D_RenderTarget* left) {
    if (left == gStereo.renderer->topTarget) return gStereo.renderer->topTargetRight;
    N3DSSurface* surface = N3DSEye_surface(left);
    return surface != NULL && surface->rightValid ? surface->rightTarget : NULL;
}

C3D_RenderTarget* N3DSEye_makeTarget(const C3D_RenderTarget* left, const C3D_Tex** copyFrom) {
    N3DSRenderer* renderer = gStereo.renderer;
    N3DSSurface* surface = N3DSEye_surface(left);
    if (surface == NULL || surface->texture.data == NULL) return NULL;
    if (surface->rightTarget != NULL && (surface->rightTexture.width != surface->texture.width ||
            surface->rightTexture.height != surface->texture.height)) {
        N3DSStereo_releaseRight(renderer, surface);
    }
    if (!N3DSStereo_allocRight(renderer, surface)) return NULL;
    surface->rightValid = true;
    *copyFrom = &surface->texture;
    return surface->rightTarget;
}

bool N3DSEye_drop(const C3D_RenderTarget* left) {
    N3DSSurface* surface = N3DSEye_surface(left);
    if (surface == NULL) return false;
    N3DSStereo_releaseRight(gStereo.renderer, surface);
    return true;
}

bool N3DSEye_texture(const void* leftData, C3D_Tex* right) {
    N3DSRenderer* renderer = gStereo.renderer;
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        const N3DSSurface* surface = &renderer->surfaces[i];
        if (!surface->exists || !surface->rightValid || surface->texture.data != leftData) continue;
        *right = surface->rightTexture;
        return true;
    }
    return false;
}

// After the GUI, before the overlays: writes the frame's list out. Returns whether the frame is in 3D.
bool N3DSRenderer_stereoFinish(Renderer* base) {
    (void) base;
    // What follows (the overlays) is drawn for each eye on its own. The game's drawing is all recorded: now the wait
    // for the previous frame, and the list goes out.
    N3DSRenderer_gpuSync();
    N3DSGfx_submit();
    N3DSGfx_setMirror(false);
    N3DSStereo_setShown(gStereo.wanted && (gStereo.listFrame || gStereo.shownLastFrame));
    return gStereo.wanted && gStereo.listFrame;
}
