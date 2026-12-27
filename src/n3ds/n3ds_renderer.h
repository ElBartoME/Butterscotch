#pragma once

#include "../renderer.h"

#include <citro3d.h>

#ifndef RUNNER_DEFINED
#define RUNNER_DEFINED
typedef struct Runner Runner;
#endif

Renderer* N3DSRenderer_create(void);
bool N3DSRenderer_isReady(Renderer* renderer);
const char* N3DSRenderer_getStartupError(Renderer* renderer);
void N3DSRenderer_beginOverlay(Renderer* renderer);
void N3DSRenderer_beginBottomScreenGUIEx(Renderer* renderer, int32_t guiW, int32_t guiH, float scaleX, float scaleY, float offsetX, float offsetY);
void N3DSRenderer_beginBottomScreenGUI(Renderer* renderer, int32_t guiW, int32_t guiH);
void N3DSRenderer_endBottomScreenGUI(Renderer* renderer);
void N3DSRenderer_beginTopScreenGUI(Renderer* renderer, int32_t guiW, int32_t guiH);
void N3DSRenderer_endTopScreenGUI(Renderer* renderer);
void N3DSRenderer_beginBottomScreenGUI2x(Renderer* renderer, int32_t guiW, int32_t guiH);
void N3DSRenderer_endBottomScreenGUI2x(Renderer* renderer);
void N3DSRenderer_beginTopScreenGUI(Renderer* renderer, int32_t guiW, int32_t guiH);
void N3DSRenderer_endTopScreenGUI(Renderer* renderer);
void N3DSRenderer_beginTopScreenGUI2x(Renderer* renderer, int32_t guiW, int32_t guiH);
void N3DSRenderer_endTopScreenGUI2x(Renderer* renderer);
bool N3DSRenderer_isTopScreenGUIActive(Renderer* renderer);
bool N3DSRenderer_isTopScreenBattleViewActive(Renderer* renderer);
void N3DSRenderer_setTopScreenBattleViewActive(Renderer* renderer, bool active);
uint32_t N3DSRenderer_getResidentAtlasVRAMBytes(Renderer* renderer);
uint32_t N3DSRenderer_getResidentAtlasVRAMLimitBytes(Renderer* renderer);
uint32_t N3DSRenderer_getResidentAtlasPageCount(Renderer* renderer);
uint32_t N3DSRenderer_getResidentAtlasPageLimit(Renderer* renderer);
uint32_t N3DSRenderer_getResidentDirectAssetVRAMBytes(Renderer* renderer);
uint32_t N3DSRenderer_getResidentDirectAssetVRAMLimitBytes(Renderer* renderer);
uint32_t N3DSRenderer_getFrameFragmentDraws(Renderer* renderer);
uint32_t N3DSRenderer_getFrameSpriteDrawCalls(Renderer* renderer);
uint32_t N3DSRenderer_getFrameSpritePartDrawCalls(Renderer* renderer);
uint32_t N3DSRenderer_getFrameDirectSpriteHits(Renderer* renderer);
uint32_t N3DSRenderer_getFrameDirectAssetLoads(Renderer* renderer);
uint32_t N3DSRenderer_getFrameTextureSwitches(Renderer* renderer);
uint32_t N3DSRenderer_getFrameTextGlyphDraws(Renderer* renderer);
uint32_t N3DSRenderer_getFrameTextTenthsMs(Renderer* renderer);
int32_t N3DSRenderer_findTileEntryIndex(Renderer* renderer, int32_t backgroundIndex, int32_t srcX, int32_t srcY, int32_t srcW, int32_t srcH);
bool N3DSRenderer_drawCachedTileEntry(Renderer* renderer, int32_t tileEntryIndex, float drawX, float drawY, float xscale, float yscale, uint32_t color, float alpha);
// Loads the textures a room is likely to need (call when the room changes).
void N3DSRenderer_prewarmRoom(Renderer* renderer, Runner* runner);
void N3DSRenderer_importReadAhead(Renderer* renderer);
// The frame gate (see n3ds_renderer.c): frameGate opens the GPU frame if it isn't open (C3D_FrameBegin: waits for the
// previous frame and the vblank); frameEnd submits it.
void N3DSRenderer_frameGate(void);
void N3DSRenderer_setPaceLate(bool on); // off: citro3d's own vblank sync (comparisons)
// The GPU draws one frame while the next is prepared (on by default).
void N3DSRenderer_setPipeline(bool on);
bool N3DSRenderer_pipelined(void);
void N3DSRenderer_gpuSync(void); // waits for the GPU and begins citro3d's frame, if the recording is open
bool N3DSRenderer_gpuBegun(void); // citro3d's frame has begun: the GPU wait is behind this frame
void N3DSRenderer_frameEnd(void);
// Starts the GPU on the frame so far (it otherwise starts at the frame's end), so it draws while the CPU goes on.
void N3DSRenderer_submitEarly(void);
void N3DSRenderer_setEarlyInViews(bool on);
double N3DSRenderer_frameSpanMs(void);
uint32_t N3DSRenderer_tickDelta(void);
// Before a citro3d call that adds a GX command of its own mid-frame (C3D_RenderTargetClear, C2D_TargetClear).
void N3DSRenderer_beforeGxCommand(void);
// Before memory the GPU may be reading is freed or rewritten: waits for what has been submitted early.
void N3DSRenderer_gpuBarrier(void);
// Every pixel of the texture page item is opaque (known once its page has been loaded; false until then).
bool N3DSRenderer_isTPAGOpaque(Renderer* renderer, int32_t tpagIndex);
bool N3DSRenderer_frameIsOpen(void);
double N3DSRenderer_frameWaitMs(void);
double N3DSRenderer_frameGpuMs(void);
double N3DSRenderer_takeStereoReplayMs(void);
void N3DSRenderer_takeShown(int which, uint32_t interval[4], uint32_t margin[4]);
C3D_RenderTarget* N3DSRenderer_getTopTarget(Renderer* renderer);
C3D_RenderTarget* N3DSRenderer_getTopTargetRight(Renderer* renderer);
C3D_RenderTarget* N3DSRenderer_getBottomTarget(Renderer* renderer);
// Deletes surfaces freed during earlier frames. Call outside C3D_FrameBegin/End; all = everything (shutdown).
void N3DSRenderer_collectGarbage(Renderer* renderer, bool all);
// Stereoscopic 3D (far layers behind the screen; see n3ds_stereo.inc). Prepare before the frame's step, Finish after
// its GUI (it draws the right eye; returns whether the frame is in 3D).
void N3DSRenderer_stereoConfigure(bool enabled, int32_t farDepth, int32_t midDepth, float maxShift);
bool N3DSRenderer_stereoEnabled(void);
void N3DSRenderer_stereoSetEnabled(bool enabled);
void N3DSRenderer_stereoSetSplit(bool on); // the split view (on by default)
void N3DSRenderer_stereoSetList(bool on);  // the right eye from the drawing list (on by default)
// The top screen's overlays (the pause screen's frozen frame, the FPS counter, ...) in 3D: draw them again between
// these when begin says so. frozen: the frozen frame is shown.
bool N3DSRenderer_beginRightEyeOverlay(Renderer* renderer, bool frozen);
void N3DSRenderer_endRightEyeOverlay(Renderer* renderer, bool frozen);
#ifdef N3DS_HWTEST
// 3D frames since the last call with a surface shown flat / with a 16-bit right-eye copy of a 32-bit surface, and the
// least free VRAM (KB) at a frame's end.
typedef struct { uint32_t frames, flat, lowColour, minFreeKb; } N3DSStereoVramStats;
N3DSStereoVramStats N3DSRenderer_takeStereoVramStats(void);
void N3DSRenderer_noteStereoVram(Renderer* renderer); // once per frame
#endif
#if defined(N3DS_FRAME_PROFILER) || defined(N3DS_HWTEST)
void N3DSRenderer_logVramState(Renderer* renderer, const char* tag);
#endif
void N3DSRenderer_stereoStatus(char* out, size_t size); // a line for the debug monitor
// Views drawn into a surface nothing reads are not drawn (their Draw events still run); on by default.
void N3DSRenderer_setSkipHiddenViews(bool on);
void N3DSRenderer_stereoPrepare(Renderer* renderer, bool gameOnTop);
bool N3DSRenderer_stereoFinish(Renderer* renderer);
void N3DSRenderer_holdTopPicture(Renderer* renderer);
void N3DSRenderer_captureHoldPicture(Renderer* renderer);
void N3DSRenderer_holdKeepPicture(bool on);
void N3DSRenderer_logDiag(Renderer* renderer);
// Stretch the game to the whole top screen (else integer scale, centred).
void N3DSRenderer_setStretchToScreen(Renderer* renderer, bool stretch);
// 1x / 2x screen modes: the game's picture at this scale on the top screen, centred (0: the usual fit).
void N3DSRenderer_setFixedScale(Renderer* renderer, int32_t scale);
// Sends the game's screen (RENDER_TARGET_HOST_FRAMEBUFFER) to the bottom screen, 1:1 (the pause screen).
void N3DSRenderer_setHostScreenBottom(Renderer* renderer, bool bottom);
// Keeps the last finished top-screen frame (call right after C3D_FrameBegin) / shows it / lets it go.
bool N3DSRenderer_captureFrozenTop(Renderer* renderer);
void N3DSRenderer_drawFrozenTop(Renderer* renderer);
void N3DSRenderer_dropFrozenTop(Renderer* renderer);
// Keeps the finished bottom screen (the pause screen; call right after C3D_FrameBegin) / shows it.
bool N3DSRenderer_captureBottomSnapshot(Renderer* renderer);
bool N3DSRenderer_hasBottomSnapshot(Renderer* renderer);
void N3DSRenderer_drawBottomSnapshot(Renderer* renderer);
// Plain citro2d drawing in screen pixels on top of the game's frame (top or bottom screen).
#define N3DS_OVERLAY_DEPTH 1.0f
void N3DSRenderer_beginScreenOverlay(Renderer* renderer, bool top);
void N3DSRenderer_endScreenOverlay(Renderer* renderer);
