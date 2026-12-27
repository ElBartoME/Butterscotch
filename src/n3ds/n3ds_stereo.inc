// ===[ Stereoscopic 3D ]===
//
// With the 3D option on and the slider up, far layers sit behind the screen: the room backgrounds and the parallax
// backdrop (oBackground, depth 1000) all the way, the background tiles and objects (depth 50..999: AM2R's back tiles
// at 100..200, the water and lava backdrops) half as far. Everything nearer, Samus, the terrain (tiles at -100), the
// HUD and menus, stays on the screen's plane.
//
// The game's own code runs once a frame, for the left eye, as without 3D: Draw events change game state, so running
// them twice is not an option. Instead every renderer call that draws or changes drawing state from the frame's opening
// to the end of the GUI is recorded (n3ds_stereo_vtable.inc), and played back afterwards for the right eye:
//   - the top screen's target is swapped for its right-eye one;
//   - every surface the frame drew into has a right-eye copy (made when it is first bound in a recorded frame: a copy
//     of its pixels then, or a clear for a new one), swapped in for the playback, so the game's chain of surfaces
//     (AM2R 1.5 draws the room into its widescreen surface, which then goes to the screen) runs again in full for
//     that eye; surfaces not drawn into are the same for both eyes and are read as they are;
//   - a far layer's drawing into the view's target is shifted left for the left eye and right for the right eye
//     (stereoShiftX, added where room coordinates become target pixels).
//   - a surface the game frees during the frame is kept until the right eye is drawn (N3DSStereo_deferFree).
// So the GPU draws the top screen twice; the CPU only replays renderer calls (no game code). Only surfaces whose pixels
// differ for the right eye and reach the screen are drawn again (N3DSStereo_findDependent).
//
// Split view: most of a view's drawing is near (the terrain, Samus, enemies), and the near part is the same for both
// eyes. So once the view's far layers are drawn, the near drawables go into a separate transparent layer (the fg
// layer: the view surface's texture is swapped for it), kept premultiplied (the blend's alpha factors are adjusted),
// and laid over the view surface when the view ends. The right eye then draws only the far layers and lays the same fg
// layer over them. This holds for blending that only adds to or fades what is below (normal, additive); anything else
// drawn into the view in the near part (subtractive light, a clear, the view read back) ends the split there: what
// was drawn so far is laid down, and the rest of the view is drawn into it directly for both eyes.
//
// 3D is off (and costs nothing) with the option off, the slider down, on the pause screen (the game's picture is on the
// bottom screen) and in any frame where a right-eye copy could not be made (VRAM); right-eye copies are given back
// after a couple of seconds without 3D.

#define N3DS_STEREO_RECORD_ALIGN 8u
#define N3DS_STEREO_FAINT_ALPHA 0.5f
#define N3DS_STEREO_UNREAD_FRAMES 30u
#define N3DS_STEREO_UNREAD_RELEASE_FRAMES 120u
#define N3DS_STEREO_CALL_DRAW 1u
#define N3DS_STEREO_CALL_CLEAR 2u
#define N3DS_STEREO_CALL_COPY 4u
#define N3DS_STEREO_VRAM_MARGIN (512u * 1024u) // VRAM left for the game's own surfaces after a right-eye copy
#define N3DS_STEREO_IDLE_RELEASE_FRAMES 1u

typedef struct {
    uint16_t fn;
    uint16_t size;    // whole record, header included, a multiple of N3DS_STEREO_RECORD_ALIGN
    uint32_t snapshot; // index into gStereo.snapshots
    float factor;     // 0 (screen plane), 0.5 (half way), 1 (far)
    int32_t target;   // the target bound when the call was made
#ifdef N3DS_FRAME_PROFILER
    int32_t fillLabel; // what was being drawn (the fill counter's label)
    int32_t pad;
#endif
} N3DSStereoRecordHeader;

// The Renderer fields the 3DS renderer reads besides its arguments (draw_set_font and the like, the view's port, the
// GML matrices), as they were at each recorded call.
typedef struct {
    uint32_t drawColor;
    float drawAlpha;
    int32_t drawFont;
    int32_t drawHalign;
    int32_t drawValign;
    int32_t circlePrecision;
    int32_t CPortX, CPortY, CPortW, CPortH;
    int32_t currentShader;
    int32_t cameraCurrent;
    bool texFilter;
    BlendFactors blendFactors;
    Matrix4f previousViewMatrix;
    Matrix4f gmlMatrices[MATRICES_MAX];
} N3DSStereoBaseState;

// The 3DS renderer's own drawing state: the playback starts from the state the recording started from, and the left
// eye's end state comes back afterwards (the overlays and the next frame carry on from it).
#define N3DS_STEREO_STATE_FIELDS(X) \
    X(currentTargetSurface) X(targetW) X(targetH) X(vpX) X(vpY) X(vpW) X(vpH) X(gameW) X(gameH) X(windowW) X(windowH) \
    X(blendMode) X(blendSrcAlphaFactor) X(blendDstAlphaFactor) X(fogEnabled) X(fogColor) X(presentX) X(presentY) \
    X(presentScale) X(frameScaleX) X(frameScaleY) X(frameOffsetX) X(frameOffsetY) X(portOffsetX) X(portOffsetY) \
    X(viewX) X(viewY) X(viewScaleX) X(viewScaleY) X(blendEnabled) X(blendEquation) X(blendSrcFactor) X(blendDstFactor) \
    X(alphaTestEnabled) X(alphaTestRef) X(clearColor) X(clearAlpha) X(bottomScreenGuiActive) X(topScreenGuiActive) \
    X(topScreenGui2xActive) X(topScreenBattleViewActive) X(textLinearFilterActive) X(savedFrameScaleX) \
    X(savedFrameScaleY) X(savedFrameOffsetX) X(savedFrameOffsetY) X(savedPortOffsetX) X(savedPortOffsetY) \
    X(savedViewX) X(savedViewY) X(savedViewScaleX) X(savedViewScaleY) X(frameSequence) X(feedbackFrame)

typedef struct {
#define N3DS_STEREO_STATE_DECL(f) __typeof__(((N3DSRenderer*) 0)->f) f;
    N3DS_STEREO_STATE_FIELDS(N3DS_STEREO_STATE_DECL)
#undef N3DS_STEREO_STATE_DECL
    bool colorWrite[4];
} N3DSStereoState;

#define N3DS_STEREO_MAX_SPLITS 2

// One split view: the view surface, the records drawn into its fg layer ([start, end), byte offsets into records),
// and the fg layer (kept from frame to frame; while the split is active it holds the view's own texture and the view
// holds the layer's).
typedef struct {
    int32_t surface;
    size_t start;
    size_t end;
    bool done;
    C3D_Tex texture;
    C3D_RenderTarget* target;
    C3D_RenderTarget* layerTarget; // the fg layer's target, while it stands in for the view's
} N3DSStereoSplit;

// A surface the game freed during a recorded frame: kept (as it was) until the right eye has been drawn, since the
// frame may have drawn into it or read it before freeing it (AM2R frees its transition picture every frame).
typedef struct {
    int32_t id;
    bool raised;         // put back in its slot for the right eye
    N3DSSurface surface; // the freed surface
    N3DSSurface slot;    // what its slot held meanwhile (a freed entry), while raised
} N3DSStereoZombie;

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
    bool recording;
    bool replaying;
    bool quietBind; // a bind that only restores the state (no drawing): leaves the right-eye copies alone
    bool failed;    // a right-eye copy could not be made: this frame is shown flat
    int32_t viewTarget; // the target bound as the view's drawing started (shifts apply to drawing into it only)
    N3DSStereoState startState;
    uint8_t* records; // stb_ds array of bytes
    char* strings;    // stb_ds array
    N3DSStereoBaseState* snapshots; // stb_ds array
    uint32_t idleFrames;
    bool shownLastFrame;
    uint32_t loggedFailures;
    uint8_t* eyeDependent; // stb_ds array, per surface id: this frame, the right eye's pixels differ from the left's
    // Split views (one per view, AM2R 1.5 draws two: view 0 into the application surface, which it doesn't show,
    // and view 1 into its widescreen surface).
    size_t lastRecordOffset;
    N3DSStereoSplit splits[N3DS_STEREO_MAX_SPLITS];
    int32_t splitCount;  // made this frame
    int32_t activeSplit; // -1: none
    bool viewSplitTried; // this view has had its split (or its chance at one)
    bool splitEnabled;   // cheats.ini stereo_split
    bool useList;        // cheats.ini stereo_list: the right eye is the drawing list written out again (n3ds_gfx.c)
    bool listFrame;      // this frame is drawn that way
    N3DSStereoZombie* zombies; // stb_ds array: surfaces freed this frame, freed for good after the right eye
    // Statistics of the last frame in 3D (debug monitor): how the split went, calls recorded and played back.
    const char* splitReason;
    const char* lastSplitReason;
    uint32_t replayedCalls;
    uint32_t lastRecordedCalls;
    uint32_t lastReplayedCalls;
    uint32_t recordedCalls;
    uint32_t viewDrawsBeforeSplit;
    uint32_t lastViewDrawsBeforeSplit;
    char splitDetail[48];      // what ended the split (debug monitor)
    char lastSplitDetail[48];
    uint32_t flatSurfaces;     // this frame: surfaces shown flat for want of VRAM
    uint32_t lastFlatSurfaces;
} gStereo = {
    .enabled = false,
    .farDepth = 1000,
    .midDepth = 50,
    .maxShift = 5.0f,
    .viewTarget = INT32_MIN,
    .activeSplit = -1,
    .splitEnabled = true,
    .useList = true,
};

static void N3DSStereo_captureState(const N3DSRenderer* renderer, N3DSStereoState* state) {
#define N3DS_STEREO_STATE_COPY(f) state->f = renderer->f;
    N3DS_STEREO_STATE_FIELDS(N3DS_STEREO_STATE_COPY)
#undef N3DS_STEREO_STATE_COPY
    memcpy(state->colorWrite, renderer->colorWrite, sizeof(state->colorWrite));
}

static void N3DSStereo_applyState(N3DSRenderer* renderer, const N3DSStereoState* state) {
#define N3DS_STEREO_STATE_RESTORE(f) renderer->f = state->f;
    N3DS_STEREO_STATE_FIELDS(N3DS_STEREO_STATE_RESTORE)
#undef N3DS_STEREO_STATE_RESTORE
    memcpy(renderer->colorWrite, state->colorWrite, sizeof(renderer->colorWrite));
    // What citro3d has now is not what this state had: make the next calls set it again.
    renderer->activeSceneTarget = N3DS_SCENE_TARGET_NONE;
    renderer->appliedBlendKey = 0;
    renderer->lastDrawTexture = NULL;
    memset(renderer->tileCullKey, 0xFF, sizeof(renderer->tileCullKey)); // NaNs: never equal to a real key
}

static void N3DSStereo_captureBase(const Renderer* base, N3DSStereoBaseState* out) {
    memset(out, 0, sizeof(*out));
    out->drawColor = base->drawColor;
    out->drawAlpha = base->drawAlpha;
    out->drawFont = base->drawFont;
    out->drawHalign = base->drawHalign;
    out->drawValign = base->drawValign;
    out->circlePrecision = base->circlePrecision;
    out->CPortX = base->CPortX;
    out->CPortY = base->CPortY;
    out->CPortW = base->CPortW;
    out->CPortH = base->CPortH;
    out->currentShader = base->currentShader;
    out->cameraCurrent = base->cameraCurrent;
    out->texFilter = base->texFilter;
    out->blendFactors = base->blendFactors;
    out->previousViewMatrix = base->previousViewMatrix;
    memcpy(out->gmlMatrices, base->gmlMatrices, sizeof(out->gmlMatrices));
}

// Cheap fields first: most calls change nothing, and the matrices are most of the bytes.
static bool N3DSStereo_baseEquals(const Renderer* base, const N3DSStereoBaseState* s) {
    return base->drawColor == s->drawColor && base->drawAlpha == s->drawAlpha && base->drawFont == s->drawFont &&
        base->drawHalign == s->drawHalign && base->drawValign == s->drawValign &&
        base->circlePrecision == s->circlePrecision && base->CPortX == s->CPortX && base->CPortY == s->CPortY &&
        base->CPortW == s->CPortW && base->CPortH == s->CPortH && base->currentShader == s->currentShader &&
        base->cameraCurrent == s->cameraCurrent && base->texFilter == s->texFilter &&
        memcmp(&base->blendFactors, &s->blendFactors, sizeof(s->blendFactors)) == 0 &&
        memcmp(base->gmlMatrices, s->gmlMatrices, sizeof(s->gmlMatrices)) == 0 &&
        memcmp(&base->previousViewMatrix, &s->previousViewMatrix, sizeof(s->previousViewMatrix)) == 0;
}

static void N3DSStereo_applyBase(Renderer* base, const N3DSStereoBaseState* in) {
    base->drawColor = in->drawColor;
    base->drawAlpha = in->drawAlpha;
    base->drawFont = in->drawFont;
    base->drawHalign = in->drawHalign;
    base->drawValign = in->drawValign;
    base->circlePrecision = in->circlePrecision;
    base->CPortX = in->CPortX;
    base->CPortY = in->CPortY;
    base->CPortW = in->CPortW;
    base->CPortH = in->CPortH;
    base->currentShader = in->currentShader;
    base->cameraCurrent = in->cameraCurrent;
    base->texFilter = in->texFilter;
    base->blendFactors = in->blendFactors;
    base->previousViewMatrix = in->previousViewMatrix;
    memcpy(base->gmlMatrices, in->gmlMatrices, sizeof(base->gmlMatrices));
}

static bool N3DSStereo_isRecording(void) {
    return gStereo.recording && !gStereo.replaying;
}

// How far back what is being drawn now goes: 1 far, 0.5 half way, 0 on the screen.
static float N3DSStereo_factor(const N3DSRenderer* renderer) {
    const Renderer* base = &renderer->base;
    if (!base->stereoDepthValid || renderer->currentTargetSurface != gStereo.viewTarget) return 0.0f;
    if (base->stereoDepth >= gStereo.farDepth) return 1.0f;
    if (base->stereoDepth >= gStereo.midDepth) return 0.5f;
    return 0.0f;
}

static void* N3DSStereo_push(Renderer* base, uint16_t fn, size_t argsSize) {
    size_t size = sizeof(N3DSStereoRecordHeader) + argsSize;
    size = (size + N3DS_STEREO_RECORD_ALIGN - 1u) & ~(size_t) (N3DS_STEREO_RECORD_ALIGN - 1u);
    if (size > UINT16_MAX) return NULL;
    // The base state, as a new snapshot only when it changed since the last one.
    ptrdiff_t count = arrlen(gStereo.snapshots);
    if (count == 0 || !N3DSStereo_baseEquals(base, &gStereo.snapshots[count - 1])) {
        N3DSStereoBaseState now;
        N3DSStereo_captureBase(base, &now);
        arrput(gStereo.snapshots, now);
        count++;
    }
    size_t at = arrlenu(gStereo.records);
    gStereo.lastRecordOffset = at;
    arrsetlen(gStereo.records, at + size);
    N3DSStereoRecordHeader* header = (N3DSStereoRecordHeader*) (gStereo.records + at);
    memset(header, 0, size);
    header->fn = fn;
    header->size = (uint16_t) size;
    header->snapshot = (uint32_t) (count - 1);
    header->factor = N3DSStereo_factor((N3DSRenderer*) base);
    header->target = ((N3DSRenderer*) base)->currentTargetSurface;
#ifdef N3DS_FRAME_PROFILER
    header->fillLabel = gN3DSFillLabel;
#endif
    return header + 1;
}

static uint32_t N3DSStereo_storeString(const char* text) {
    uint32_t at = (uint32_t) arrlenu(gStereo.strings);
    size_t len = text != NULL ? strlen(text) : 0;
    arrsetlen(gStereo.strings, at + len + 1);
    if (len > 0) memcpy(gStereo.strings + at, text, len);
    gStereo.strings[at + len] = '\0';
    return at;
}

static const char* N3DSStereo_string(uint32_t at) {
    return gStereo.strings + at;
}

// The live (left-eye) call: far layers move left; the split view starts or ends (see above).
static void N3DSStereo_splitBeforeCall(N3DSRenderer* renderer, uint32_t flags, int32_t sampled, float alpha);

// alpha: how opaque a drawn surface is (1 for other calls).
static void N3DSStereo_beginLiveCall(Renderer* base, uint32_t flags, int32_t sampled, float alpha) {
    if (!N3DSStereo_isRecording()) return;
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    N3DSStereo_splitBeforeCall(renderer, flags, sampled, alpha);
    float factor = N3DSStereo_factor(renderer);
    // Whether the target now differs per eye (copies: their destination is settled at the frame's end).
    if ((flags & N3DS_STEREO_CALL_DRAW) != 0 && (flags & N3DS_STEREO_CALL_COPY) == 0) {
        N3DSSurface* target = N3DSRenderer_getSurface(renderer, renderer->currentTargetSurface);
        const N3DSSurface* source = sampled >= 0 ? N3DSRenderer_getSurface(renderer, sampled) : NULL;
        if (target != NULL && (factor > 0.0f || (source != NULL && source->stereoDiffers))) target->stereoDiffers = true;
    }
    if (factor > 0.0f) renderer->stereoShiftX = -floorf(gStereo.shift * factor + 0.5f);
}

static void N3DSStereo_endLiveCall(Renderer* base) {
    ((N3DSRenderer*) base)->stereoShiftX = 0.0f;
}

// ---[ Hidden views ]---
//
// A view drawn into a surface whose pixels nothing has read for a while (AM2R 1.5's view 0, drawn into the
// application surface while the game shows its widescreen surface) is drawn for nothing. Its Draw events still run
// (some of the game's logic lives in them), but their drawing into that surface is dropped. Drawing into other
// surfaces from those events still happens. Once something reads the surface again, the view is drawn again from the
// next frame on. cheats.ini skip_hidden_view=0 turns this off.
#define N3DS_HIDDEN_VIEW_FRAMES 30u

static struct {
    bool enabled;
    bool inView;
    bool viewHidden;
    int32_t viewTarget;
    uint32_t dropped;     // this frame
    uint32_t lastDropped; // the last frame's
    uint32_t frame;
} gHidden = { .enabled = true };

static void N3DSHidden_noteRead(Renderer* base, int32_t surfaceID) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    N3DSSurface* surface = N3DSRenderer_getSurface(renderer, surfaceID);
    if (surface != NULL) surface->lastReadFrame = renderer->frameSequence;
}

static bool N3DSHidden_dropDraw(Renderer* base, uint32_t flags) {
    // The clear of the frame's first target (Runner_drawViews, before any view) when that is a hidden view's surface:
    // AM2R 1.5 clears its application surface every frame and never shows it.
    if (!gHidden.inView && (flags & N3DS_STEREO_CALL_CLEAR) != 0 && gHidden.enabled) {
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

void N3DSRenderer_setSkipHiddenViews(bool on) {
    gHidden.enabled = on;
}

static void N3DSStereo_beginView(Renderer* base) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    gStereo.viewTarget = renderer->currentTargetSurface;
    gStereo.viewSplitTried = false;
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
    if (gHidden.enabled && surface != NULL && !autoDrawn && !renderer->hostOnBottom &&
        renderer->frameSequence - surface->lastReadFrame > N3DS_HIDDEN_VIEW_FRAMES &&
        renderer->frameSequence - surface->lastViewFrame <= 1u) {
        gHidden.viewHidden = true;
    }
    if (surface != NULL) surface->lastViewFrame = renderer->frameSequence;
}

static bool N3DSStereo_replayTargetOk(Renderer* base, int32_t surfaceID) {
    return surfaceID == RENDER_TARGET_HOST_FRAMEBUFFER || N3DSRenderer_getSurface((N3DSRenderer*) base, surfaceID) != NULL;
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
    surface->rightNeedsClear = false;
}

static void N3DSStereo_releaseAllRight(N3DSRenderer* renderer) {
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) N3DSStereo_releaseRight(renderer, &renderer->surfaces[i]);
}

static void N3DSStereo_invalidateSurface(Renderer* base, int32_t surfaceID) {
    N3DSSurface* surface = N3DSRenderer_getSurface((N3DSRenderer*) base, surfaceID);
    if (surface == NULL) return;
    if (gStereo.useList) {
        // Its pixels are about to be replaced by ones both eyes share.
        N3DSRenderer_gpuSync();
        N3DSGfx_submit();
        N3DSStereo_releaseRight((N3DSRenderer*) base, surface);
    } else {
        surface->rightValid = false;
    }
}

// Gives a surface its right-eye texture if it has none (from the surface pool first: freed textures of that size wait
// there and hold VRAM).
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

// lowColour: a 16-bit copy will do when a 32-bit one doesn't fit (a right-eye copy, not a layer that needs its alpha).
// A layer may take the last of the VRAM too: without it the view cannot be split.
static bool N3DSStereo_allocRightEx(N3DSRenderer* renderer, N3DSSurface* surface, bool lowColour) {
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
            (lowColour && fmt == GPU_RGBA8 && N3DSStereo_allocTexture(renderer, &tmp, w, h, GPU_RGBA5551));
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

static bool N3DSStereo_allocRight(N3DSRenderer* renderer, N3DSSurface* surface) {
    return N3DSStereo_allocRightEx(renderer, surface, true);
}

// Draws a whole texture 1:1 into a target of the same size, replacing its pixels (alpha too).
static void N3DSStereo_gpuCopy(N3DSRenderer* renderer, C3D_Tex* source, C3D_RenderTarget* dest) {
    N3DSRenderer_flushC2DQueue(renderer);
    Tex3DS_SubTexture sub;
    memset(&sub, 0, sizeof(sub));
    sub.width = source->width;
    sub.height = source->height;
    sub.left = 0.0f;
    sub.top = 1.0f;
    sub.right = 1.0f;
    sub.bottom = 0.0f;
    C2D_Image image = { .tex = source, .subtex = &sub };
    C2D_SceneBegin(dest);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_TexSetFilter(source, GPU_NEAREST, GPU_NEAREST);
    C2D_DrawImageAt(image, 0.0f, 0.0f, 0.5f, NULL, 1.0f, 1.0f);
    C2D_Flush();
    // citro3d's state is no longer the renderer's: the caller's bind sets it again.
    renderer->appliedBlendKey = 0;
    renderer->activeSceneTarget = N3DS_SCENE_TARGET_NONE;
    renderer->lastDrawTexture = NULL;
}

// A surface is about to be drawn into. Recording: it gets its right-eye copy (as it is now) if it has none that is up to
// date. Not recording: drawing goes to the left copy only, so the right one is out of date.
static void N3DSStereo_onBindSurface(N3DSRenderer* renderer, N3DSSurface* surface) {
    if (gStereo.useList) return; // copies are made as the list is written out (N3DSEye_makeTarget)
    if (gStereo.replaying || gStereo.quietBind) return;
    if (!gStereo.recording) {
        surface->rightValid = false;
        return;
    }
    if (surface->rightValid) return;
    if (surface->texture.data == NULL || surface->target == NULL) {
        gStereo.failed = true;
        return;
    }
    if (surface->rightTarget != NULL && (surface->rightTexture.width != surface->texture.width ||
            surface->rightTexture.height != surface->texture.height)) {
        N3DSStereo_releaseRight(renderer, surface);
    }
    if (surface->stereoIndependent) return; // the same for both eyes (until it isn't: N3DSStereo_findDependent)
    if (!N3DSStereo_allocRight(renderer, surface)) {
        // No VRAM for it: this surface is shown flat (N3DSStereo_findDependent tries again at the frame's end).
        surface->stereoIndependent = true;
        return;
    }
    if (surface->needsClear) {
        surface->rightNeedsClear = true;
    } else {
        // Nothing has drawn into the surface yet this frame (this is its first bind): the right eye starts from the
        // same pixels. Copied by the GPU, in the frame's command order (the CPU can't write VRAM).
        N3DSStereo_gpuCopy(renderer, &surface->texture, surface->rightTarget);
        surface->rightNeedsClear = false;
    }
    surface->rightValid = true;
}

// Puts a captured state back with its target bound in citro3d (binding resets the mapping, so the state goes back
// after it too).
static void N3DSStereo_restoreBound(N3DSRenderer* renderer, const N3DSStereoState* state) {
    N3DSStereo_applyState(renderer, state);
    N3DSRenderer_bindTarget(renderer, state->currentTargetSurface, true);
    uint8_t scene = renderer->activeSceneTarget;
    N3DSStereo_applyState(renderer, state);
    renderer->activeSceneTarget = scene;
    N3DSRenderer_applyBlendState(renderer);
    N3DSRenderer_applyAlphaState(renderer);
}

static void N3DSStereo_swapEyes(N3DSRenderer* renderer) {
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* surface = &renderer->surfaces[i];
        // A valid right-eye copy holds what the right eye sees: drawn this frame (it differs) or kept from an earlier
        // one (a surface that differs and isn't drawn into now). Those that don't differ have none.
        if (!surface->exists || !surface->rightValid || surface->rightTarget == NULL) continue;
        C3D_Tex tex = surface->texture;
        surface->texture = surface->rightTexture;
        surface->rightTexture = tex;
        C3D_RenderTarget* target = surface->target;
        surface->target = surface->rightTarget;
        surface->rightTarget = target;
        bool clear = surface->needsClear;
        surface->needsClear = surface->rightNeedsClear;
        surface->rightNeedsClear = clear;
        surface->image.tex = &surface->texture;
    }
    C3D_RenderTarget* top = renderer->topTarget;
    renderer->topTarget = renderer->topTargetRight;
    renderer->topTargetRight = top;
}

static bool N3DSStereo_deferFree(Renderer* base, int32_t surfaceID) {
    if (!N3DSStereo_isRecording()) return false;
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    if (base->runner != NULL && surfaceID == base->runner->applicationSurfaceId) return false; // never freed
    N3DSSurface* surface = N3DSRenderer_getSurface(renderer, surfaceID);
    if (surface == NULL) return false;
    if (gStereo.activeSplit >= 0 && gStereo.splits[gStereo.activeSplit].surface == surfaceID) return false;
    N3DSRenderer_flushC2DQueue(renderer);
    if (renderer->currentTargetSurface == surfaceID) N3DSRenderer_bindTarget(renderer, RENDER_TARGET_HOST_FRAMEBUFFER, true);
    N3DSStereoZombie zombie;
    memset(&zombie, 0, sizeof(zombie));
    zombie.id = surfaceID;
    zombie.surface = *surface;
    arrput(gStereo.zombies, zombie);
    // The game sees it freed now; its textures stay with the zombie.
    surface->exists = false;
    surface->target = NULL;
    memset(&surface->texture, 0, sizeof(surface->texture));
    surface->rightTarget = NULL;
    memset(&surface->rightTexture, 0, sizeof(surface->rightTexture));
    surface->rightValid = false;
    return true;
}

// Puts the frame's freed surfaces back in their slots for the right eye (unless a new surface took the slot).
static void N3DSStereo_raiseZombies(N3DSRenderer* renderer) {
    for (ptrdiff_t i = 0; i < arrlen(gStereo.zombies); i++) {
        N3DSStereoZombie* zombie = &gStereo.zombies[i];
        if (zombie->id < 0 || zombie->id >= (int32_t) arrlen(renderer->surfaces) || renderer->surfaces[zombie->id].exists) continue;
        zombie->slot = renderer->surfaces[zombie->id];
        renderer->surfaces[zombie->id] = zombie->surface;
        renderer->surfaces[zombie->id].image.tex = &renderer->surfaces[zombie->id].texture;
        zombie->raised = true;
    }
}

// Frees the frame's freed surfaces for good (after taking them out of their slots again).
static void N3DSStereo_buryZombies(N3DSRenderer* renderer) {
    for (ptrdiff_t i = 0; i < arrlen(gStereo.zombies); i++) {
        N3DSStereoZombie* zombie = &gStereo.zombies[i];
        if (zombie->raised) {
            zombie->surface = renderer->surfaces[zombie->id];
            renderer->surfaces[zombie->id] = zombie->slot;
        }
        N3DSRenderer_releaseSurfaceTexture(renderer, &zombie->surface);
    }
    arrsetlen(gStereo.zombies, 0);
}

// A 16-bit right-eye copy stands in while VRAM is short (the right eye then shows steps in gradients): once a 32-bit
// one fits, it is given up, and the surface's next bind makes it again in 32 bit.
static void N3DSStereo_upgradeRight(N3DSRenderer* renderer) {
    uint32_t free = vramSpaceFree();
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* surface = &renderer->surfaces[i];
        if (surface->rightTarget == NULL || surface->texture.fmt != GPU_RGBA8 || surface->rightTexture.fmt != GPU_RGBA5551) continue;
        uint32_t size = (uint32_t) surface->texture.width * (uint32_t) surface->texture.height * 4u;
        if (free < size + 64u * 1024u) continue;
        free -= size;
        N3DSStereo_releaseRight(renderer, surface);
    }
}

// The frame opens (N3DSRenderer_frameGate): start recording if this frame is in 3D.
static void N3DSStereo_frameOpened(void) {
    N3DSRenderer* renderer = gStereo.renderer;
    arrsetlen(gStereo.records, 0);
    arrsetlen(gStereo.strings, 0);
    arrsetlen(gStereo.snapshots, 0);
    gStereo.failed = false;
    gStereo.viewTarget = INT32_MIN;
    gStereo.activeSplit = -1;
    gStereo.splitCount = 0;
    gStereo.viewSplitTried = false;
    for (int i = 0; i < N3DS_STEREO_MAX_SPLITS; i++) {
        gStereo.splits[i].done = false;
        gStereo.splits[i].surface = -1;
    }
    gStereo.splitReason = gStereo.splitEnabled ? "none" : "off";
    gStereo.splitDetail[0] = '\0';
    gStereo.viewDrawsBeforeSplit = 0;
    gStereo.flatSurfaces = 0;
    bool in3d = renderer != NULL && gStereo.wanted && renderer->topTargetRight != NULL;
    gStereo.listFrame = gStereo.useList && in3d;
    N3DSGfx_setMirror(gStereo.listFrame);
    if (renderer != NULL) {
        memset(renderer->tileCullKey, 0xFF, sizeof(renderer->tileCullKey)); // the culling margin may have changed
        renderer->cullPad = gStereo.listFrame ? gStereo.maxShift + 1.0f : 0.0f;
        // Without 3D nothing keeps the right-eye copies up to date.
        if (gStereo.useList && !in3d) N3DSStereo_releaseAllRight(renderer);
    }
    gStereo.recording = !gStereo.useList && in3d;
    if (gStereo.recording) {
        N3DSStereo_upgradeRight(renderer);
        N3DSStereo_captureState(renderer, &gStereo.startState);
    }
}

static u64 gStereoReplayTicks = 0;

// The CPU time the right eye's replay took since the last call, in ms.
double N3DSRenderer_takeStereoReplayMs(void) {
    double ms = (double) gStereoReplayTicks * 1000.0 / (double) SYSCLOCK_ARM11;
    gStereoReplayTicks = 0;
    return ms;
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

// ---[ Split view ]---

static bool N3DSStereo_isDependent(int32_t surfaceID);

// Binds the current target in citro3d again and reapplies the blend (after drawing into another target).
static void N3DSStereo_rebindCurrent(N3DSRenderer* renderer) {
    N3DSSurface* surface = N3DSRenderer_getSurface(renderer, renderer->currentTargetSurface);
    if (surface != NULL && surface->target != NULL) {
        C2D_SceneBegin(surface->target);
        renderer->activeSceneTarget = N3DS_SCENE_TARGET_SURFACE;
    } else {
        N3DSRenderer_sceneBeginTarget(renderer, renderer->hostOnBottom ? N3DS_SCENE_TARGET_BOTTOM : N3DS_SCENE_TARGET_TOP, true);
    }
    renderer->appliedBlendKey = 0;
    renderer->lastDrawTexture = NULL;
    N3DSRenderer_applyBlendState(renderer);
    N3DSRenderer_applyAlphaState(renderer);
}

// The blend now draws into a premultiplied layer correctly: what it does to the colour below is a fixed fade (by the
// source's alpha) or nothing, plus something that doesn't depend on what is below.
static bool N3DSStereo_splitBlendOk(const N3DSRenderer* renderer) {
    if (!renderer->blendEnabled) return false;
    switch (renderer->blendEquation) {
        case bm_subtract:
        case bm_reverse_subtract:
        case bm_min:
        case bm_max:
            return false;
        default:
            break;
    }
    GPU_BLENDFACTOR src = N3DSRenderer_blendFactor(renderer->blendSrcFactor, GPU_SRC_ALPHA);
    GPU_BLENDFACTOR dst = N3DSRenderer_blendFactor(renderer->blendDstFactor, GPU_ONE_MINUS_SRC_ALPHA);
    if (dst != GPU_ONE_MINUS_SRC_ALPHA && dst != GPU_ONE) return false;
    return src == GPU_ZERO || src == GPU_ONE || src == GPU_SRC_ALPHA || src == GPU_SRC_COLOR ||
        src == GPU_ONE_MINUS_SRC_ALPHA || src == GPU_ONE_MINUS_SRC_COLOR;
}

// Drawing into the fg layer: its alpha is the coverage (1 - how much of what is below shows through).
static void N3DSStereo_adjustSplitAlpha(const N3DSRenderer* renderer, GPU_BLENDFACTOR dst, GPU_BLENDFACTOR* srcA, GPU_BLENDFACTOR* dstA) {
    if (gStereo.activeSplit < 0 || renderer->currentTargetSurface != gStereo.splits[gStereo.activeSplit].surface) return;
    if (dst == GPU_ONE) {
        *srcA = GPU_ZERO;
        *dstA = GPU_ONE;
    } else {
        *srcA = GPU_ONE;
        *dstA = GPU_ONE_MINUS_SRC_ALPHA;
    }
}

// Lays an fg layer (premultiplied) over a target of the same size.
// Only the part the surface uses (GML's size, e.g. 426x240 of a 512x256 texture): the rest is never read.
static void N3DSStereo_composite(N3DSRenderer* renderer, C3D_Tex* layer, C3D_RenderTarget* dest, int32_t usedW, int32_t usedH) {
    N3DSRenderer_flushC2DQueue(renderer);
    Tex3DS_SubTexture sub;
    memset(&sub, 0, sizeof(sub));
    if (usedW <= 0 || usedW > layer->width) usedW = layer->width;
    if (usedH <= 0 || usedH > layer->height) usedH = layer->height;
    sub.width = (u16) usedW;
    sub.height = (u16) usedH;
    sub.left = 0.0f;
    sub.top = 1.0f;
    sub.right = (float) usedW / (float) layer->width;
    sub.bottom = 1.0f - (float) usedH / (float) layer->height;
    C2D_Image image = { .tex = layer, .subtex = &sub };
    C2D_SceneBegin(dest);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    C3D_TexSetFilter(layer, GPU_NEAREST, GPU_NEAREST);
    C2D_DrawImageAt(image, 0.0f, 0.0f, 0.5f, NULL, 1.0f, 1.0f);
    C2D_Flush();
}

static void N3DSStereo_swapFg(N3DSSurface* surface, N3DSStereoSplit* split) {
    C3D_Tex tex = surface->texture;
    surface->texture = split->texture;
    split->texture = tex;
    C3D_RenderTarget* target = surface->target;
    surface->target = split->target;
    split->target = target;
    surface->image.tex = &surface->texture;
}

static void N3DSStereo_releaseFg(N3DSRenderer* renderer, N3DSStereoSplit* split) {
    if (split->target != NULL || split->texture.data != NULL) {
        N3DSDeferredSurfaceFree pending = { .target = split->target, .texture = split->texture, .frame = renderer->frameSequence };
        arrput(renderer->deferredSurfaceFrees, pending);
    }
    split->target = NULL;
    memset(&split->texture, 0, sizeof(split->texture));
}

// A split's fg layer, the size and format of the view's texture.
static bool N3DSStereo_ensureFg(N3DSRenderer* renderer, N3DSStereoSplit* split, const C3D_Tex* like) {
    if (split->target != NULL && split->texture.width == like->width && split->texture.height == like->height &&
        split->texture.fmt == like->fmt) {
        return true;
    }
    N3DSStereo_releaseFg(renderer, split);
    N3DSSurface tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.texture = *like; // only for the size and format
    if (!N3DSStereo_allocRightEx(renderer, &tmp, false)) return false;
    split->texture = tmp.rightTexture;
    split->target = tmp.rightTarget;
    return true;
}

static void N3DSStereo_endSplit(N3DSRenderer* renderer, size_t end) {
    if (gStereo.activeSplit < 0) return;
    N3DSStereoSplit* split = &gStereo.splits[gStereo.activeSplit];
    gStereo.activeSplit = -1;
    N3DSRenderer_flushC2DQueue(renderer);
    split->end = end;
    N3DSSurface* view = N3DSRenderer_getSurface(renderer, split->surface);
    if (view == NULL || view->target != split->layerTarget) {
        // The view surface went away (or was remade) meanwhile: nothing to lay down. Its old texture (held here) goes.
        N3DSStereo_releaseFg(renderer, split);
        split->done = false;
        gStereo.failed = true;
        gStereo.splitReason = "gone";
        N3DSStereo_rebindCurrent(renderer);
        return;
    }
    split->done = true;
    N3DSStereo_swapFg(view, split);
    N3DSStereo_composite(renderer, &split->texture, view->target, view->width, view->height);
    N3DSStereo_rebindCurrent(renderer);
}

static void N3DSStereo_splitBeforeCall(N3DSRenderer* renderer, uint32_t flags, int32_t sampled, float alpha) {
    // A surface that differs per eye (AM2R's transition picture): drawing it belongs to each eye's own drawing, not to
    // the fg layer both eyes share. A faint one stays in the layer, with the left eye's pixels for both: AM2R's lava
    // and water ripple lays a copy of the last frame over the liquid at 0.2, and ending the split there made the
    // right eye draw the whole near part of those rooms again.
    const N3DSSurface* source = sampled >= 0 ? N3DSRenderer_getSurface(renderer, sampled) : NULL;
    bool sampledDiffers = source != NULL && source->stereoDiffers && alpha >= N3DS_STEREO_FAINT_ALPHA;
    if (gStereo.activeSplit >= 0) {
        int32_t surface = gStereo.splits[gStereo.activeSplit].surface;
        bool intoView = (flags & N3DS_STEREO_CALL_DRAW) != 0 && renderer->currentTargetSurface == surface;
        bool end = (flags & N3DS_STEREO_CALL_COPY) != 0 || sampled == surface ||
            (intoView && ((flags & N3DS_STEREO_CALL_CLEAR) != 0 || N3DSStereo_factor(renderer) > 0.0f ||
                sampledDiffers || !N3DSStereo_splitBlendOk(renderer)));
        // This call was recorded already (lastRecordOffset): it comes after the fg layer is laid down.
        if (end) {
            gStereo.splitReason = (flags & N3DS_STEREO_CALL_COPY) != 0 ? "copy" : sampled == surface ? "read"
                : (flags & N3DS_STEREO_CALL_CLEAR) != 0 ? "clear" : N3DSStereo_factor(renderer) > 0.0f ? "far"
                : sampledDiffers ? "eyes" : "blend";
            if (sampledDiffers) {
                Runner* runner = renderer->base.runner;
                snprintf(gStereo.splitDetail, sizeof(gStereo.splitDetail), " s%ld %ux%u%s d%ld", (long) sampled,
                    (unsigned) source->width, (unsigned) source->height,
                    runner != NULL && sampled == runner->applicationSurfaceId ? " app" : "",
                    renderer->base.stereoDepthValid ? (long) renderer->base.stereoDepth : -99999L);
            }
            N3DSStereo_endSplit(renderer, gStereo.lastRecordOffset);
        }
        return;
    }
    if ((flags & N3DS_STEREO_CALL_DRAW) == 0 || renderer->currentTargetSurface != gStereo.viewTarget ||
        !renderer->base.stereoDepthValid || N3DSStereo_factor(renderer) > 0.0f) {
        return;
    }
    N3DSSurface* view = N3DSRenderer_getSurface(renderer, gStereo.viewTarget);
    gStereo.viewDrawsBeforeSplit++;
    if (gStereo.viewSplitTried || !gStereo.splitEnabled || gStereo.splitCount >= N3DS_STEREO_MAX_SPLITS ||
        (flags & (N3DS_STEREO_CALL_CLEAR | N3DS_STEREO_CALL_COPY)) != 0 || sampled == gStereo.viewTarget ||
        sampledDiffers || !N3DSStereo_splitBlendOk(renderer)) {
        return;
    }
    if (view == NULL || view->target == NULL || view->needsClear) return;
    gStereo.viewSplitTried = true;
    N3DSStereoSplit* split = &gStereo.splits[gStereo.splitCount];
    if (!N3DSStereo_ensureFg(renderer, split, &view->texture)) {
        gStereo.splitReason = "vram";
        return;
    }
    N3DSRenderer_flushC2DQueue(renderer);
    N3DSStereo_swapFg(view, split);
    split->layerTarget = view->target;
    N3DSRenderer_beforeGxCommand();
    C3D_RenderTargetClear(view->target, C3D_CLEAR_ALL, 0, 0);
    N3DSHook_forgetTarget(view->target);
    split->surface = gStereo.viewTarget;
    split->start = gStereo.lastRecordOffset;
    split->done = false;
    gStereo.activeSplit = gStereo.splitCount++;
    gStereo.splitReason = "ok";
    gStereo.viewDrawsBeforeSplit--; // the one that started it
    N3DSStereo_rebindCurrent(renderer); // the fg layer bound, the blend with its alpha factors
}

// The right eye's view surface gets the fg layer at the point the left eye's did.
static void N3DSStereo_replayComposite(N3DSRenderer* renderer, N3DSStereoSplit* split) {
    // A view the same for both eyes (or not shown) is read as the left eye left it (fg layer included).
    if (!split->done || !N3DSStereo_isDependent(split->surface)) return;
    N3DSSurface* view = N3DSRenderer_getSurface(renderer, split->surface);
    if (view == NULL || view->target == NULL || split->target == NULL) return;
    N3DSStereo_composite(renderer, &split->texture, view->target, view->width, view->height);
    N3DSStereo_rebindCurrent(renderer);
}

static void N3DSStereo_endView(Renderer* base) {
    gHidden.inView = false;
    if (gStereo.activeSplit >= 0) N3DSStereo_endSplit((N3DSRenderer*) base, arrlenu(gStereo.records));
}

#include "n3ds_stereo_vtable.inc"

// One line for the debug monitor: the last 3D frame's split (none: never started; ok; or what ended it), the
// view's near draws made before it started, and the calls recorded / drawn again for the right eye.
void N3DSRenderer_stereoStatus(char* out, size_t size) {
    if (!gStereo.shownLastFrame || gStereo.lastSplitReason == NULL) {
        snprintf(out, size, "h%lu 3D off v%lu", (unsigned long) gHidden.lastDropped, (unsigned long) (vramSpaceFree() / 1024u));
        return;
    }
    snprintf(out, size, "h%lu 3D %s%s b%lu %lu/%lu f%lu v%lu", (unsigned long) gHidden.lastDropped, gStereo.lastSplitReason,
        gStereo.lastSplitDetail,
        (unsigned long) gStereo.lastViewDrawsBeforeSplit, (unsigned long) gStereo.lastReplayedCalls,
        (unsigned long) gStereo.lastRecordedCalls, (unsigned long) gStereo.lastFlatSurfaces,
        (unsigned long) (vramSpaceFree() / 1024u));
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
    uint32_t surfBytes = 0, rightBytes = 0, poolBytes = 0, splitBytes = 0, deferredBytes = 0;
    uint32_t liveCount = 0, rightCount = 0;
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* sf = &renderer->surfaces[i];
        if (sf->exists && sf->texture.data != NULL) { surfBytes += sf->texture.size; liveCount++; }
        if (sf->rightTexture.data != NULL) { rightBytes += sf->rightTexture.size; rightCount++; }
    }
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfacePool); i++) poolBytes += renderer->surfacePool[i].texture.size;
    for (ptrdiff_t i = 0; i < arrlen(renderer->deferredSurfaceFrees); i++) deferredBytes += renderer->deferredSurfaceFrees[i].texture.size;
    for (int i = 0; i < N3DS_STEREO_MAX_SPLITS; i++) splitBytes += gStereo.splits[i].texture.size;
    logInfo("VramState[%s]: free %lu KB | surfaces %lu (%lu KB) | right copies %lu (%lu KB) | fg layers %lu KB | pool %d (%lu KB) | "
        "deferred %d (%lu KB) | tile chunks %lu KB | atlas %lu KB direct %lu KB | wanted %d idle %lu flat %lu\n",
        tag, (unsigned long) (vramSpaceFree() / 1024u), (unsigned long) liveCount, (unsigned long) (surfBytes / 1024u),
        (unsigned long) rightCount, (unsigned long) (rightBytes / 1024u), (unsigned long) (splitBytes / 1024u),
        (int) arrlen(renderer->surfacePool), (unsigned long) (poolBytes / 1024u),
        (int) arrlen(renderer->deferredSurfaceFrees), (unsigned long) (deferredBytes / 1024u),
        (unsigned long) (renderer->tileLayerChunkVRAMBytes / 1024u),
        (unsigned long) (renderer->residentAtlasVRAMBytes / 1024u), (unsigned long) (renderer->residentDirectAssetVRAMBytes / 1024u),
        (int) gStereo.wanted, (unsigned long) gStereo.idleFrames, (unsigned long) gStereo.flatSurfaces);
    for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) {
        N3DSSurface* sf = &renderer->surfaces[i];
        if (!sf->exists || sf->texture.data == NULL) continue;
        logInfo("VramState[%s]:   surface %d %dx%d tex %ux%u fmt %d %lu KB%s%s\n", tag, (int) i, (int) sf->width, (int) sf->height,
            (unsigned) sf->texture.width, (unsigned) sf->texture.height, (int) sf->texture.fmt, (unsigned long) (sf->texture.size / 1024u),
            sf->rightTexture.data == NULL ? "" : sf->rightTexture.fmt == sf->texture.fmt ? " +right" : " +right16", sf->stereoIndependent ? " flat" : "");
    }
}
#endif

void N3DSRenderer_stereoSetSplit(bool on) {
    gStereo.splitEnabled = on;
}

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
    // frame before touches the renderer, which opens the next frame, recorded as flat since 3D wasn't wanted yet).
    // Nothing is drawn yet, so the recording starts now.
    if (gStereo.useList && gStereo.wanted && !gStereo.listFrame && renderer != NULL && renderer->topTargetRight != NULL &&
        N3DSRenderer_frameIsOpen()) {
        gStereo.listFrame = true;
        N3DSGfx_setMirror(true);
        renderer->cullPad = gStereo.maxShift + 1.0f;
    }
    if (!gStereo.useList && gStereo.wanted && !gStereo.recording && renderer != NULL && renderer->topTargetRight != NULL &&
        N3DSRenderer_frameIsOpen() && arrlenu(gStereo.records) == 0) {
        gStereo.recording = true;
        N3DSStereo_captureState(renderer, &gStereo.startState);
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

static bool N3DSStereo_isDependent(int32_t surfaceID) {
    return surfaceID >= 0 && surfaceID < (int32_t) arrlen(gStereo.eyeDependent) && gStereo.eyeDependent[surfaceID];
}

// Which surfaces the right eye sees differently this frame: those a far layer was drawn into, and those that something
// different was drawn into (the view's surface into AM2R's screen surface, and so on). Something different is a
// surface that differs this frame, or one not drawn into this frame that keeps a right-eye copy from an earlier one
// (AM2R shows its last widescreen picture, untouched, during a room transition). The rest (the light map, the HUD's
// and Samus's surfaces, ...) are the same for both eyes: the playback skips drawing into them, and the right eye reads
// the left eye's pixels. A surface that differs but can't get a right-eye copy (VRAM) is shown flat.
static bool N3DSStereo_findDependent(N3DSRenderer* renderer) {
    size_t surfaceCount = (size_t) arrlen(renderer->surfaces);
    arrsetlen(gStereo.eyeDependent, surfaceCount);
    if (surfaceCount > 0) memset(gStereo.eyeDependent, 0, surfaceCount);
    uint8_t* written = NULL;
    arrsetlen(written, surfaceCount);
    if (surfaceCount > 0) memset(written, 0, surfaceCount);
    size_t end = arrlenu(gStereo.records);
    for (size_t at = 0; at + sizeof(N3DSStereoRecordHeader) <= end;) {
        const N3DSStereoRecordHeader* header = (const N3DSStereoRecordHeader*) (gStereo.records + at);
        if (header->size < sizeof(N3DSStereoRecordHeader) || at + header->size > end) break;
        int32_t sampled = -1, dest = header->target;
        if (N3DSStereo_callInfo(header->fn, header + 1, &sampled, &dest) && dest >= 0 && (size_t) dest < surfaceCount) {
            written[dest] = 1;
        }
        at += header->size;
    }
    // Calls come in drawing order, so one pass settles a chain that runs forwards; more catch one that reads a surface
    // before it is drawn into later in the frame.
    for (int pass = 0; pass < 3; pass++) {
        bool changed = false;
        for (size_t at = 0; at + sizeof(N3DSStereoRecordHeader) <= end;) {
            const N3DSStereoRecordHeader* header = (const N3DSStereoRecordHeader*) (gStereo.records + at);
            if (header->size < sizeof(N3DSStereoRecordHeader) || at + header->size > end) break;
            at += header->size;
            int32_t sampled = -1, dest = header->target;
            if (!N3DSStereo_callInfo(header->fn, header + 1, &sampled, &dest) || dest < 0 || (size_t) dest >= surfaceCount ||
                gStereo.eyeDependent[dest]) {
                continue;
            }
            bool sampledDiffers = false;
            if (sampled >= 0 && (size_t) sampled < surfaceCount) {
                const N3DSSurface* source = N3DSRenderer_getSurface(renderer, sampled);
                sampledDiffers = gStereo.eyeDependent[sampled] ||
                    (!written[sampled] && source != NULL && source->rightValid && source->rightTarget != NULL);
            }
            if (header->factor > 0.0f || sampledDiffers) {
                gStereo.eyeDependent[dest] = 1;
                changed = true;
            }
        }
        if (!changed) break;
    }
    // Drawn into this frame: a surface that differs keeps (or gets) its right-eye copy; one that doesn't is marked so
    // the next frames make it none.
    uint32_t now = renderer->frameSequence;
    uint8_t* needRight = NULL;
    arrsetlen(needRight, surfaceCount);
    if (surfaceCount > 0) memset(needRight, 0, surfaceCount);
    for (size_t i = 0; i < surfaceCount; i++) {
        N3DSSurface* surface = N3DSRenderer_getSurface(renderer, (int32_t) i);
        if (surface == NULL) continue;
        if (!written[i]) {
            surface->writeStreak = 0;
            // A right-eye copy kept from an earlier frame that the right eye hasn't read for a while (AM2R's
            // transition picture, long after the transition) gives its VRAM back.
            if (surface->rightTarget != NULL && now - surface->rightReadFrame > N3DS_STEREO_UNREAD_RELEASE_FRAMES &&
                now - surface->lastWriteFrame > N3DS_STEREO_UNREAD_RELEASE_FRAMES) {
                N3DSStereo_releaseRight(renderer, surface);
            }
            continue;
        }
        surface->writeStreak = surface->lastWriteFrame == now - 1u ? surface->writeStreak + 1u : 1u;
        surface->lastWriteFrame = now;
        surface->stereoDiffers = gStereo.eyeDependent[i] != 0;
        // Drawn into every frame but never read by the right eye (AM2R's ripple copies the frame each frame and lays
        // it over the liquid faintly, the left eye's copy for both): the right eye needn't draw it.
        if (gStereo.eyeDependent[i] && surface->writeStreak > N3DS_STEREO_UNREAD_FRAMES &&
            now - surface->rightReadFrame > N3DS_STEREO_UNREAD_FRAMES) {
            gStereo.eyeDependent[i] = 0;
        }
        if (gStereo.eyeDependent[i]) {
            surface->stereoIndependent = false;
            if (!surface->rightValid) needRight[i] = 1; // allocated below, once the copies nothing needs any more are given back
        } else if (!surface->stereoIndependent) {
            surface->stereoIndependent = true;
            N3DSStereo_releaseRight(renderer, surface);
        }
    }
    // The copies of surfaces that stopped needing one are released now (above), so the ones that need one find the
    // room (the first frames of a room, where which surface needs a copy changes: 'flat' for a frame otherwise).
    for (size_t i = 0; i < surfaceCount; i++) {
        if (!needRight[i]) continue;
        N3DSSurface* surface = N3DSRenderer_getSurface(renderer, (int32_t) i);
        if (surface == NULL) continue;
        // It was the same for both eyes until now: the right eye starts from the left's pixels (as they are after the
        // left eye's drawing; the playback draws over them).
        bool got = N3DSStereo_allocRight(renderer, surface);
        if (!got) {
            // Out of VRAM: a copy the right eye read longer ago than this surface's (or never: a fresh surface that
            // got one before it was known which surfaces matter) goes to this surface; the loser is flat for a frame
            // at most, the next frames settle it (the first frame after unpausing needs more copies than fit).
            for (int tries = 0; tries < 3 && !got; tries++) {
                N3DSSurface* victim = NULL;
                for (size_t j = 0; j < surfaceCount; j++) {
                    N3DSSurface* other = N3DSRenderer_getSurface(renderer, (int32_t) j);
                    if (other == NULL || j == i || other->rightTarget == NULL || needRight[j]) continue;
                    if (other->rightReadReal >= surface->rightReadReal) continue;
                    if (victim == NULL || other->rightReadReal < victim->rightReadReal) victim = other;
                }
                if (victim == NULL) break;
                victim->stereoIndependent = true;
                N3DSStereo_releaseRight(renderer, victim);
                N3DSRenderer_releaseDeferredNow(renderer);
                got = N3DSStereo_allocRight(renderer, surface);
            }
        }
        if (got) {
            N3DSStereo_gpuCopy(renderer, &surface->texture, surface->rightTarget);
            surface->rightNeedsClear = false;
            surface->rightValid = true;
        } else {
            gStereo.eyeDependent[i] = 0; // shown flat
        }
    }
    arrfree(needRight);
    arrfree(written);
    return true;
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

void N3DSRenderer_stereoSetList(bool on) {
    gStereo.useList = on;
}

// After the GUI, before the overlays: plays the frame back for the right eye. Returns whether the frame is in 3D.
bool N3DSRenderer_stereoFinish(Renderer* base) {
    N3DSRenderer* renderer = (N3DSRenderer*) base;
    if (gStereo.useList) {
        // What follows (the overlays) is drawn for each eye on its own. The game's drawing is all recorded: now the
        // wait for the previous frame, and the list goes out.
        N3DSRenderer_gpuSync();
        N3DSGfx_submit();
        N3DSGfx_setMirror(false);
        N3DSStereo_setShown(gStereo.wanted && (gStereo.listFrame || gStereo.shownLastFrame));
        return gStereo.wanted && gStereo.listFrame;
    }
    if (gStereo.activeSplit >= 0) N3DSStereo_endSplit(renderer, arrlenu(gStereo.records));
    bool recorded = gStereo.recording;
    gStereo.recording = false;
    // The 3D mode stays on while 3D is wanted, even for a frame shown flat (citro3d then shows the left picture to both
    // eyes): turning it off and on again for one frame flickers.
    // A frame that wasn't recorded (the frame opened before 3D was wanted) keeps the mode as it was: toggling it for one
    // frame is the flicker.
    N3DSStereo_setShown(gStereo.wanted && (recorded || gStereo.shownLastFrame));
    bool show = recorded && !gStereo.failed && !renderer->hostOnBottom && arrlenu(gStereo.records) > 0;
    N3DSStereoState endState;
    N3DSStereoBaseState endBase;
    if (show) {
        N3DSRenderer_flushC2DQueue(renderer);
        N3DSStereo_captureState(renderer, &endState);
        N3DSStereo_captureBase(base, &endBase);
        N3DSStereo_raiseZombies(renderer);
        show = N3DSStereo_findDependent(renderer);
        if (!show) {
            N3DSStereo_buryZombies(renderer);
            // Its copies may have changed citro3d's target and state.
            gStereo.quietBind = true;
            N3DSStereo_restoreBound(renderer, &endState);
            gStereo.quietBind = false;
        }
    }
#ifdef N3DS_FRAME_PROFILER
    if (!show && gStereo.wanted) {
        static uint32_t loggedFlat = 0;
        if (loggedFlat++ < 400u) {
            logInfo("3D flat frame %lu: %s (recorded %d, failed %d, hostOnBottom %d, records %lu, split %s%s, flatSurfaces %lu, vram free %lu KB)\n",
                (unsigned long) renderer->frameSequence,
                !recorded ? "not recorded" : gStereo.failed ? "failed" : renderer->hostOnBottom ? "host on bottom" :
                arrlenu(gStereo.records) == 0 ? "nothing recorded" : "findDependent said no",
                (int) recorded, (int) gStereo.failed, (int) renderer->hostOnBottom, (unsigned long) arrlenu(gStereo.records),
                gStereo.splitReason != NULL ? gStereo.splitReason : "-", gStereo.splitDetail, (unsigned long) gStereo.flatSurfaces,
                (unsigned long) (vramSpaceFree() / 1024u));
        }
    }
#endif
    if (!show) {
        N3DSStereo_buryZombies(renderer);
        // The left eye drew alone: the right-eye copies it drew into no longer match.
        if (recorded) {
            for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) renderer->surfaces[i].rightValid = false;
        }
        // Without 3D (slider down, pause screen) the right-eye copies give their VRAM back at once: the pause screen's
        // map wants a lot of it.
        if (!gStereo.wanted && gStereo.idleFrames < N3DS_STEREO_IDLE_RELEASE_FRAMES) {
            if (++gStereo.idleFrames == N3DS_STEREO_IDLE_RELEASE_FRAMES) {
                N3DSStereo_releaseAllRight(renderer);
                for (int i = 0; i < N3DS_STEREO_MAX_SPLITS; i++) N3DSStereo_releaseFg(renderer, &gStereo.splits[i]);
                for (ptrdiff_t i = 0; i < arrlen(renderer->surfaces); i++) renderer->surfaces[i].stereoIndependent = false;
            }
        }
        return false;
    }
    gStereo.idleFrames = 0;

    N3DSRenderer_flushC2DQueue(renderer);
    bool endDepthValid = base->stereoDepthValid;
    C3D_RenderTarget* bottom = renderer->bottomTarget;
    renderer->bottomTarget = NULL; // the right eye's playback leaves the bottom screen alone

    N3DSStereo_swapEyes(renderer);
    gStereo.replaying = true;
    N3DSStereo_restoreBound(renderer, &gStereo.startState);
    base->stereoDepthValid = false;
    float rightShift = gStereo.shift;
    uint32_t currentSnapshot = UINT32_MAX;
    bool discard = false;
    int32_t nextComposite = 0; // splits are made in record order and don't overlap
    u64 replayStartTick = svcGetSystemTick();
    gStereo.replayedCalls = 0;
    gStereo.recordedCalls = 0;
    size_t at = 0, end = arrlenu(gStereo.records);
    while (at + sizeof(N3DSStereoRecordHeader) <= end) {
        const N3DSStereoRecordHeader* header = (const N3DSStereoRecordHeader*) (gStereo.records + at);
        if (header->size < sizeof(N3DSStereoRecordHeader) || at + header->size > end) break;
        gStereo.recordedCalls++;
        size_t offset = at;
        at += header->size;
        while (nextComposite < gStereo.splitCount && offset >= gStereo.splits[nextComposite].end) {
            N3DSStereo_replayComposite(renderer, &gStereo.splits[nextComposite++]);
        }
        int32_t sampled = -1, dest = header->target;
        bool draws = N3DSStereo_callInfo(header->fn, header + 1, &sampled, &dest);
        // Drawing into a surface that is the same for both eyes: already done by the left eye.
        if (draws && dest != RENDER_TARGET_HOST_FRAMEBUFFER && !N3DSStereo_isDependent(dest)) continue;
        // A view's near part: it is in the fg layer, laid over the right eye's far layers at the split's end.
        if (draws && nextComposite < gStereo.splitCount) {
            const N3DSStereoSplit* split = &gStereo.splits[nextComposite];
            if (split->done && dest == split->surface && offset >= split->start && offset < split->end) continue;
        }
        if (header->snapshot != currentSnapshot && header->snapshot < (uint32_t) arrlenu(gStereo.snapshots)) {
            currentSnapshot = header->snapshot;
            N3DSStereo_applyBase(base, &gStereo.snapshots[currentSnapshot]);
        }
        // These bind a target of their own (the application surface, the screen): drawing goes somewhere real again.
        if (header->fn == N3DS_STEREO_FN_beginFrame || header->fn == N3DS_STEREO_FN_endFrameEnd ||
            header->fn == N3DS_STEREO_FN_beginGUI || header->fn == N3DS_STEREO_FN_endGUI) {
            discard = false;
        }
        renderer->stereoShiftX = header->factor > 0.0f ? floorf(rightShift * header->factor + 0.5f) : 0.0f;
        if (draws) {
            gStereo.replayedCalls++;
            N3DSSurface* source = sampled >= 0 ? N3DSRenderer_getSurface(renderer, sampled) : NULL;
            if (source != NULL) { source->rightReadFrame = renderer->frameSequence; source->rightReadReal = renderer->frameSequence; }
        }
#ifdef N3DS_FRAME_PROFILER
        gN3DSFillLabel = header->fillLabel;
#endif
        N3DSStereo_replayCall(base, header->fn, header + 1, &discard);
        renderer->stereoShiftX = 0.0f;
    }
    N3DS_FILL_LABEL(N3DS_FILL_STEREO);
    while (nextComposite < gStereo.splitCount) N3DSStereo_replayComposite(renderer, &gStereo.splits[nextComposite++]);
    gStereo.lastSplitReason = gStereo.splitReason;
    memcpy(gStereo.lastSplitDetail, gStereo.splitDetail, sizeof(gStereo.lastSplitDetail));
    gStereo.lastRecordedCalls = gStereo.recordedCalls;
    gStereo.lastReplayedCalls = gStereo.replayedCalls;
    gStereo.lastViewDrawsBeforeSplit = gStereo.viewDrawsBeforeSplit;
    gStereo.lastFlatSurfaces = gStereo.flatSurfaces;
    // Fg layers of splits this frame didn't use (a view that is now hidden) give their VRAM back.
    for (int i = gStereo.splitCount; i < N3DS_STEREO_MAX_SPLITS; i++) N3DSStereo_releaseFg(renderer, &gStereo.splits[i]);
    N3DSRenderer_flushC2DQueue(renderer);
    gStereo.replaying = false;
    gStereoReplayTicks += svcGetSystemTick() - replayStartTick;
    N3DSStereo_swapEyes(renderer);
    N3DSStereo_buryZombies(renderer);
    renderer->bottomTarget = bottom;

    // Back to the left eye's end state, its target bound again (without touching the right-eye copies).
    N3DSStereo_applyBase(base, &endBase);
    base->stereoDepthValid = endDepthValid;
    gStereo.quietBind = true;
    N3DSStereo_restoreBound(renderer, &endState);
    gStereo.quietBind = false;
    return true;
}

