#ifndef BS_N3DS_GFX_H
#define BS_N3DS_GFX_H

#include <citro2d.h>
#include <stdbool.h>
#include <stdint.h>

// The 3DS renderer's drawing layer, in place of citro2d's (which only still draws the system font for the overlays).
//
// Draws are not sent to the GPU as they are made: each one writes its vertices and joins a list of batches, and the
// list is turned into GPU commands in one go (N3DSGfx_submit, before the frame is ended or split). The list is all
// there is to a frame, so it can later be built before the GPU is free, and drawn once per eye.
//
// - 20-byte vertices (citro2d: 32), a static index buffer, two vertex buffers taking turns.
// - No depth test: 2D is drawn back to front, and the screen targets need no depth buffers (VRAM).
// - No VRAM of its own.
//
// The renderer's citro2d hooks (n3ds_renderer.c) hand their draws here; the calls they don't hook (flush, scissor,
// frame split and end) are wrapped in n3ds_gfx.c itself (cmake/n3ds.cmake: -Wl,--wrap).

// After C3D_Init and C2D_Init. False: the buffers couldn't be made, and everything stays citro2d's.
bool N3DSGfx_init(void);

// Turns the pending list into GPU commands (the frame must be open).
void N3DSGfx_submit(void);

bool N3DSGfx_frameDrawOn(C3D_RenderTarget* target);
void N3DSGfx_sceneSize(uint32_t width, uint32_t height, bool tilt);
void N3DSGfx_targetClear(C3D_RenderTarget* target, uint32_t color);
void N3DSGfx_alphaBlend(GPU_BLENDEQUATION colorEq, GPU_BLENDEQUATION alphaEq, GPU_BLENDFACTOR srcClr,
    GPU_BLENDFACTOR dstClr, GPU_BLENDFACTOR srcAlpha, GPU_BLENDFACTOR dstAlpha);
void N3DSGfx_alphaTest(bool enable, GPU_TESTFUNC function, int ref);

// citro2d's calls of the same names. Images are tinted by multiplying (C2D_TintMult).
bool N3DSGfx_drawImage(C2D_Image img, const C2D_DrawParams* params, const C2D_ImageTint* tint);
bool N3DSGfx_drawRectangle(float x, float y, float z, float w, float h, u32 clr0, u32 clr1, u32 clr2, u32 clr3);
bool N3DSGfx_drawTriangle(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float x2, float y2, u32 clr2,
    float depth);
bool N3DSGfx_drawLine(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float thickness, float depth);

// What citro2d still draws itself (text, ellipses) goes between these two: the list is submitted first, so the order
// holds, and citro2d gets its own pipeline back.
void N3DSGfx_beginCitro2d(void);
void N3DSGfx_endCitro2d(void);

typedef struct {
    uint32_t quads;   // in the last finished frame
    uint32_t batches; // draw calls
    uint32_t dropped; // quads that didn't fit
} N3DSGfxStats;

N3DSGfxStats N3DSGfx_stats(void);

#endif

// ===[ 3D: the list drawn twice ]===
//
// While mirroring, what is drawn into a target that differs between the eyes is written out a second time into the
// right eye's target: far layers moved by their shift, and surfaces that have a right-eye copy read from that copy.
// The CPU records the frame once.
void N3DSGfx_setMirror(bool on);
// Whether anything is recorded and not written out, and whether it uses this target or these texture pixels.
bool N3DSGfx_pending(void);
bool N3DSGfx_references(const C3D_RenderTarget* target, const void* textureData);
bool N3DSGfx_mirroring(void);

// The renderer's side (n3ds_stereo.inc).
// Pixels the draw recorded now is moved by: left for the left eye, right for the right eye. 0: on the screen.
int N3DSEye_shift(void);
// The right eye's target for a left one, if it has one.
C3D_RenderTarget* N3DSEye_target(const C3D_RenderTarget* left);
// Makes one. copyFrom: set to the texture it has to start as a copy of. NULL: no VRAM (or no such surface).
C3D_RenderTarget* N3DSEye_makeTarget(const C3D_RenderTarget* left, const C3D_Tex** copyFrom);
// Gives it up (the surface's contents are the same for both eyes again). False: it is kept (the screen's).
bool N3DSEye_drop(const C3D_RenderTarget* left);
// The right eye's texture to read instead of the one with these pixels. False: both eyes read the same.
bool N3DSEye_texture(const void* leftData, C3D_Tex* right);
