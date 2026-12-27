#include "n3ds_gfx.h"

#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <string.h>
#include <tex3ds.h>

#include "gfx_shbin.h"
#include "../log.h"

// Vertices per frame: 4 per quad, 80 bytes a quad, two buffers (2 MB of linear memory). No VRAM.
#define GFX_MAX_QUADS 12288u
#define GFX_MAX_COMMANDS 4096u
// Kept back from recording for the quads added while writing the list out (clears and right-eye copies).
#define GFX_SUBMIT_QUADS 128u
// GPU command words left free while the list is written out: running out of the buffer is a panic in libctru.
#define GFX_CMDBUF_RESERVE_WORDS 0x1000u

_Static_assert(GFX_MAX_QUADS * 4u <= 65536u, "quad indices are 16 bits");

typedef struct {
    float x, y;
    float u, v;
    u32 color;
} GfxVertex;

enum { GFX_CMD_TARGET, GFX_CMD_CLEAR, GFX_CMD_DRAW };

// Everything a draw depends on besides its vertices. Compared as bytes: always memset before filling.
typedef struct {
    C3D_Tex tex; // a copy: the surface's struct may change (or swap eyes) before the list is submitted
    u16 sceneW, sceneH;
    u32 scissor[4]; // left, top, right, bottom
    u8 scissorMode;
    u8 tilt;
    u8 textured;
    u8 blendColorEq, blendAlphaEq, blendSrc, blendDst, blendSrcAlpha, blendDstAlpha;
    u8 alphaTest, alphaFunc, alphaRef;
    s8 shift; // 3D: how far the eyes see this draw apart, in pixels of the target (each eye moves it by this much)
} GfxState;

typedef struct {
    u8 type;
    C3D_RenderTarget* target;
    u32 clearColor;
    u32 firstQuad, quadCount;
    GfxState state;
} GfxCommand;

void N3DSRenderer_gpuSync(void); // n3ds_renderer.c
void __real_C2D_Flush(void);
void __real_C2D_SceneSize(u32 width, u32 height, bool tilt);
void __real_C2D_TargetClear(C3D_RenderTarget* target, u32 color);
bool __real_C3D_FrameDrawOn(C3D_RenderTarget* target);
void __real_C3D_AlphaBlend(GPU_BLENDEQUATION colorEq, GPU_BLENDEQUATION alphaEq, GPU_BLENDFACTOR srcClr,
    GPU_BLENDFACTOR dstClr, GPU_BLENDFACTOR srcAlpha, GPU_BLENDFACTOR dstAlpha);
void __real_C3D_AlphaTest(bool enable, GPU_TESTFUNC function, int ref);
void __real_C3D_SetScissor(GPU_SCISSORMODE mode, u32 left, u32 top, u32 right, u32 bottom);
void __real_C3D_FrameSplit(u8 flags);
void __real_C3D_FrameEnd(u8 flags);
void __real_C3D_FrameBufClear(C3D_FrameBuf* frameBuf, C3D_ClearBits clearBits, u32 clearColor, u32 clearDepth);
void __real_C3D_SyncDisplayTransfer(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 flags);
void __real_C3D_SyncTextureCopy(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 size, u32 flags);
void __real_C3D_SyncMemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e,
    u16 control1);

static struct {
    bool ready;
    DVLB_s* shader;
    shaderProgram_s program;
    int uProj;
    GfxVertex* vertices[2];
    u16* indices;
    u32 buffer;    // the one being filled
    u32 quads;     // in it
    u32 flushed;   // of them, written back from the CPU cache
    GfxCommand commands[GFX_MAX_COMMANDS];
    u32 commandCount;
    u32 batches, dropped;
    GfxState state; // what the next draw gets
    bool changed;   // since the last command: blend, scissor, scene size or target (not the texture or the shift)
    // What the GPU has been told, while pipelineBound.
    bool pipelineBound;
    bool stateEmitted;
    GfxState emitted;
    C3D_Mtx projection;
    float emittedDx;
    bool mirror;
    bool inFrame; // between C3D_FrameBegin and C3D_FrameEnd: only then can the list be written out
    bool submitting;
    C3D_RenderTarget* current; // the target the written-out list is at
    // citro3d keeps the pointer it is given, so the bound texture cannot live in the command list; two in turn, so
    // that each bind hands it another one.
    C3D_Tex boundTex[2];
    u32 boundIndex;
    N3DSGfxStats stats;
} g;

bool N3DSGfx_init(void) {
    if (g.ready) return true;
    g.vertices[0] = linearAlloc(GFX_MAX_QUADS * 4u * sizeof(GfxVertex));
    g.vertices[1] = linearAlloc(GFX_MAX_QUADS * 4u * sizeof(GfxVertex));
    g.indices = linearAlloc(GFX_MAX_QUADS * 6u * sizeof(u16));
    g.shader = DVLB_ParseFile((u32*) gfx_shbin, gfx_shbin_size);
    if (g.vertices[0] == NULL || g.vertices[1] == NULL || g.indices == NULL || g.shader == NULL) {
        logError("N3DS gfx: no linear memory for the vertex buffers: drawing stays citro2d's\n");
        if (g.vertices[0] != NULL) linearFree(g.vertices[0]);
        if (g.vertices[1] != NULL) linearFree(g.vertices[1]);
        if (g.indices != NULL) linearFree(g.indices);
        return false;
    }
    for (u32 q = 0; q < GFX_MAX_QUADS; q++) {
        u16* i = &g.indices[q * 6u];
        u16 v = (u16) (q * 4u);
        // Vertices top left, top right, bottom left, bottom right.
        i[0] = v; i[1] = v + 2; i[2] = v + 1;
        i[3] = v + 1; i[4] = v + 2; i[5] = v + 3;
    }
    GSPGPU_FlushDataCache(g.indices, GFX_MAX_QUADS * 6u * sizeof(u16));
    shaderProgramInit(&g.program);
    shaderProgramSetVsh(&g.program, &g.shader->DVLE[0]);
    g.uProj = shaderInstanceGetUniformLocation(g.program.vertexShader, "projMtx");

    g.state.blendColorEq = g.state.blendAlphaEq = GPU_BLEND_ADD;
    g.state.blendSrc = g.state.blendSrcAlpha = GPU_SRC_ALPHA;
    g.state.blendDst = g.state.blendDstAlpha = GPU_ONE_MINUS_SRC_ALPHA;
    g.state.alphaFunc = GPU_ALWAYS;
    g.ready = true;
    return true;
}

N3DSGfxStats N3DSGfx_stats(void) {
    return g.stats;
}

// ===[ Recording ]===

static GfxCommand* gfxPush(u8 type) {
    if (g.commandCount == GFX_MAX_COMMANDS) {
        // A full list goes to the GPU's command buffer now; the vertices stay where they are.
        N3DSRenderer_gpuSync();
        N3DSGfx_submit();
        if (g.commandCount == GFX_MAX_COMMANDS) g.commandCount--; // no frame to write it out into
    }
    GfxCommand* command = &g.commands[g.commandCount++];
    command->type = type;
    return command;
}

// Room for one quad in the batch of the current state and this texture (NULL: vertex colours only).
static GfxVertex* gfxQuad(const C3D_Tex* tex) {
    if (g.quads >= GFX_MAX_QUADS - GFX_SUBMIT_QUADS) {
        g.dropped++;
        return NULL;
    }
    s8 shift = (s8) (g.mirror ? N3DSEye_shift() : 0);
    // Most quads go on with the batch before them: only what differs from quad to quad is compared.
    GfxCommand* last = g.commandCount > 0 ? &g.commands[g.commandCount - 1u] : NULL;
    bool same = !g.changed && last != NULL && last->type == GFX_CMD_DRAW && last->firstQuad + last->quadCount == g.quads &&
        shift == g.state.shift && (tex != NULL) == g.state.textured &&
        (tex == NULL || memcmp(tex, &g.state.tex, sizeof(*tex)) == 0);
    if (!same) {
        g.state.shift = shift;
        g.state.textured = tex != NULL;
        if (tex != NULL) g.state.tex = *tex;
        else memset(&g.state.tex, 0, sizeof(g.state.tex));
        last = gfxPush(GFX_CMD_DRAW);
        memcpy(&last->state, &g.state, sizeof(g.state));
        last->firstQuad = g.quads;
        last->quadCount = 0;
        g.changed = false;
    }
    last->quadCount++;
    GfxVertex* v = &g.vertices[g.buffer][g.quads * 4u];
    g.quads++;
    return v;
}

static inline void gfxVertex(GfxVertex* v, float x, float y, float u, float t, u32 color) {
    v->x = x;
    v->y = y;
    v->u = u;
    v->v = t;
    v->color = color;
}

bool N3DSGfx_frameDrawOn(C3D_RenderTarget* target) {
    if (!g.ready) return __real_C3D_FrameDrawOn(target);
    if (target == NULL) return false;
    GfxCommand* command = gfxPush(GFX_CMD_TARGET);
    command->target = target;
    // As citro3d: a new target is drawn everywhere.
    g.state.scissorMode = GPU_SCISSOR_DISABLE;
    memset(g.state.scissor, 0, sizeof(g.state.scissor));
    g.changed = true;
    return true;
}

void N3DSGfx_sceneSize(uint32_t width, uint32_t height, bool tilt) {
    __real_C2D_SceneSize(width, height, tilt); // for what citro2d still draws itself
    if (!g.ready) return;
    g.state.sceneW = (u16) (tilt ? height : width);
    g.state.sceneH = (u16) (tilt ? width : height);
    g.state.tilt = tilt;
    g.changed = true;
}

void N3DSGfx_targetClear(C3D_RenderTarget* target, uint32_t color) {
    if (!g.ready) {
        __real_C2D_TargetClear(target, color);
        return;
    }
    GfxCommand* command = gfxPush(GFX_CMD_CLEAR);
    command->target = target;
    command->clearColor = color;
}

void N3DSGfx_alphaBlend(GPU_BLENDEQUATION colorEq, GPU_BLENDEQUATION alphaEq, GPU_BLENDFACTOR srcClr,
    GPU_BLENDFACTOR dstClr, GPU_BLENDFACTOR srcAlpha, GPU_BLENDFACTOR dstAlpha) {
    if (!g.ready) {
        __real_C3D_AlphaBlend(colorEq, alphaEq, srcClr, dstClr, srcAlpha, dstAlpha);
        return;
    }
    g.state.blendColorEq = (u8) colorEq;
    g.state.blendAlphaEq = (u8) alphaEq;
    g.state.blendSrc = (u8) srcClr;
    g.state.blendDst = (u8) dstClr;
    g.state.blendSrcAlpha = (u8) srcAlpha;
    g.state.blendDstAlpha = (u8) dstAlpha;
    g.changed = true;
}

void N3DSGfx_alphaTest(bool enable, GPU_TESTFUNC function, int ref) {
    if (!g.ready) {
        __real_C3D_AlphaTest(enable, function, ref);
        return;
    }
    g.state.alphaTest = enable;
    g.state.alphaFunc = (u8) function;
    g.state.alphaRef = (u8) ref;
    g.changed = true;
}

// White, with the tint's colour mixed in by its strength; the tint's alpha always counts (C2D_TintMult).
static u32 gfxTint(const C2D_ImageTint* tint, int corner) {
    if (tint == NULL) return 0xFFFFFFFFu;
    u32 color = tint->corners[corner].color;
    float blend = tint->corners[corner].blend;
    if (blend >= 1.0f) return color;
    u32 out = color & 0xFF000000u;
    for (int shift = 0; shift < 24; shift += 8) {
        float channel = (float) ((color >> shift) & 0xFFu);
        out |= (u32) (255.0f + (channel - 255.0f) * (blend > 0.0f ? blend : 0.0f) + 0.5f) << shift;
    }
    return out;
}

bool N3DSGfx_drawImage(C2D_Image img, const C2D_DrawParams* params, const C2D_ImageTint* tint) {
    bool __real_C2D_DrawImage(C2D_Image, const C2D_DrawParams*, const C2D_ImageTint*);
    if (!g.ready) return __real_C2D_DrawImage(img, params, tint);
    GfxVertex* v = gfxQuad(img.tex);
    if (v == NULL) return false;

    // From -center, |w| x |h|, turned by the angle about pos, then moved to pos.
    float x0 = -params->center.x, y0 = -params->center.y;
    float x1 = x0 + fabsf(params->pos.w), y1 = y0 + fabsf(params->pos.h);
    float px[4] = { x0, x1, x0, x1 };
    float py[4] = { y0, y0, y1, y1 };
    if (params->angle != 0.0f) {
        float s = sinf(params->angle), c = cosf(params->angle);
        for (int i = 0; i < 4; i++) {
            float x = px[i], y = py[i];
            px[i] = x * c - y * s;
            py[i] = y * c + x * s;
        }
    }

    float tu[4], tv[4];
    Tex3DS_SubTextureTopLeft(img.subtex, &tu[0], &tv[0]);
    Tex3DS_SubTextureTopRight(img.subtex, &tu[1], &tv[1]);
    Tex3DS_SubTextureBottomLeft(img.subtex, &tu[2], &tv[2]);
    Tex3DS_SubTextureBottomRight(img.subtex, &tu[3], &tv[3]);
    // A negative size flips the picture inside the same rectangle.
    int flip = (params->pos.w < 0.0f ? 1 : 0) | (params->pos.h < 0.0f ? 2 : 0);

    bool flat = tint == NULL || (memcmp(&tint->corners[0], &tint->corners[1], sizeof(C2D_Tint)) == 0 &&
        memcmp(&tint->corners[0], &tint->corners[2], sizeof(C2D_Tint)) == 0 &&
        memcmp(&tint->corners[0], &tint->corners[3], sizeof(C2D_Tint)) == 0);
    u32 color = gfxTint(tint, 0);
    for (int i = 0; i < 4; i++) {
        gfxVertex(&v[i], px[i] + params->pos.x, py[i] + params->pos.y, tu[i ^ flip], tv[i ^ flip],
            flat || i == 0 ? color : gfxTint(tint, i));
    }
    return true;
}

bool N3DSGfx_drawRectangle(float x, float y, float z, float w, float h, u32 clr0, u32 clr1, u32 clr2, u32 clr3) {
    bool __real_C2D_DrawRectangle(float, float, float, float, float, u32, u32, u32, u32);
    if (!g.ready) return __real_C2D_DrawRectangle(x, y, z, w, h, clr0, clr1, clr2, clr3);
    GfxVertex* v = gfxQuad(NULL);
    if (v == NULL) return false;
    gfxVertex(&v[0], x, y, 0.0f, 0.0f, clr0);
    gfxVertex(&v[1], x + w, y, 0.0f, 0.0f, clr1);
    gfxVertex(&v[2], x, y + h, 0.0f, 0.0f, clr2);
    gfxVertex(&v[3], x + w, y + h, 0.0f, 0.0f, clr3);
    return true;
}

bool N3DSGfx_drawTriangle(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float x2, float y2, u32 clr2,
    float depth) {
    bool __real_C2D_DrawTriangle(float, float, u32, float, float, u32, float, float, u32, float);
    if (!g.ready) return __real_C2D_DrawTriangle(x0, y0, clr0, x1, y1, clr1, x2, y2, clr2, depth);
    GfxVertex* v = gfxQuad(NULL);
    if (v == NULL) return false;
    // The quad's second triangle has two corners in one place: nothing.
    gfxVertex(&v[0], x0, y0, 0.0f, 0.0f, clr0);
    gfxVertex(&v[1], x1, y1, 0.0f, 0.0f, clr1);
    gfxVertex(&v[2], x2, y2, 0.0f, 0.0f, clr2);
    gfxVertex(&v[3], x2, y2, 0.0f, 0.0f, clr2);
    return true;
}

bool N3DSGfx_drawLine(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float thickness, float depth) {
    bool __real_C2D_DrawLine(float, float, u32, float, float, u32, float, float);
    if (!g.ready) return __real_C2D_DrawLine(x0, y0, clr0, x1, y1, clr1, thickness, depth);
    float dx = x1 - x0, dy = y1 - y0, length = sqrtf(dx * dx + dy * dy);
    if (!(length > 0.0f)) return true;
    float ux = -dy / length * thickness * 0.5f, uy = dx / length * thickness * 0.5f;
    GfxVertex* v = gfxQuad(NULL);
    if (v == NULL) return false;
    gfxVertex(&v[0], x0 - ux, y0 - uy, 0.0f, 0.0f, clr0);
    gfxVertex(&v[1], x1 - ux, y1 - uy, 0.0f, 0.0f, clr1);
    gfxVertex(&v[2], x0 + ux, y0 + uy, 0.0f, 0.0f, clr0);
    gfxVertex(&v[3], x1 + ux, y1 + uy, 0.0f, 0.0f, clr1);
    return true;
}

// ===[ Submitting ]===

static void gfxBindPipeline(void) {
    if (g.pipelineBound) return;
    C3D_BindProgram(&g.program);
    C3D_AttrInfo* attributes = C3D_GetAttrInfo();
    AttrInfo_Init(attributes);
    AttrInfo_AddLoader(attributes, 0, GPU_FLOAT, 2);         // position
    AttrInfo_AddLoader(attributes, 1, GPU_FLOAT, 2);         // texture coordinates
    AttrInfo_AddLoader(attributes, 2, GPU_UNSIGNED_BYTE, 4); // colour
    C3D_BufInfo* buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, g.vertices[g.buffer], sizeof(GfxVertex), 3, 0x210);
    for (int i = 1; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    g.pipelineBound = true;
    g.stateEmitted = false;
}

// Tells the GPU what differs between what it has and this state.
static void gfxEmitState(const GfxState* state, float dx) {
    gfxBindPipeline();
    const GfxState* old = &g.emitted;
    bool all = !g.stateEmitted;

    if (all || state->sceneW != old->sceneW || state->sceneH != old->sceneH || state->tilt != old->tilt || dx != g.emittedDx) {
        (state->tilt ? Mtx_OrthoTilt : Mtx_Ortho)(&g.projection, 0.0f, state->sceneW, state->sceneH, 0.0f, 1.0f, -1.0f, true);
        if (dx != 0.0f) Mtx_Translate(&g.projection, dx, 0.0f, 0.0f, true);
        g.emittedDx = dx;
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g.uProj, &g.projection);
    }
    if (all || state->textured != old->textured) {
        C3D_TexEnv* env = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env);
        if (state->textured) {
            C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
            C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
        } else {
            C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
            C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
        }
    }
    if (state->textured && (all || !old->textured || memcmp(&state->tex, &old->tex, sizeof(state->tex)) != 0)) {
        g.boundIndex ^= 1u;
        g.boundTex[g.boundIndex] = state->tex;
        C3D_TexBind(0, &g.boundTex[g.boundIndex]);
    }
    if (all || state->blendColorEq != old->blendColorEq || state->blendAlphaEq != old->blendAlphaEq ||
        state->blendSrc != old->blendSrc || state->blendDst != old->blendDst ||
        state->blendSrcAlpha != old->blendSrcAlpha || state->blendDstAlpha != old->blendDstAlpha) {
        __real_C3D_AlphaBlend(state->blendColorEq, state->blendAlphaEq, state->blendSrc, state->blendDst,
            state->blendSrcAlpha, state->blendDstAlpha);
    }
    if (all || state->alphaTest != old->alphaTest || state->alphaFunc != old->alphaFunc || state->alphaRef != old->alphaRef) {
        __real_C3D_AlphaTest(state->alphaTest, state->alphaFunc, state->alphaRef);
    }
    if (all || state->scissorMode != old->scissorMode || memcmp(state->scissor, old->scissor, sizeof(state->scissor)) != 0) {
        __real_C3D_SetScissor(state->scissorMode, state->scissor[0], state->scissor[1], state->scissor[2], state->scissor[3]);
    }
    g.emitted = *state;
    g.stateEmitted = true;
}

static bool gfxHasCommandRoom(void) {
    u32 size = 0, offset = 0;
    GPUCMD_GetBuffer(NULL, &size, &offset);
    return size == 0 || offset + GFX_CMDBUF_RESERVE_WORDS < size;
}

static void gfxFlushVertices(void) {
    if (g.quads == g.flushed) return;
    GSPGPU_FlushDataCache(&g.vertices[g.buffer][g.flushed * 4u], (g.quads - g.flushed) * 4u * sizeof(GfxVertex));
    g.flushed = g.quads;
}

static void gfxDrawQuads(u32 firstQuad, u32 quadCount) {
    C3D_DrawElements(GPU_TRIANGLES, (int) (quadCount * 6u), C3D_UNSIGNED_SHORT, &g.indices[firstQuad * 6u]);
    g.batches++;
}

static void gfxDrawOn(C3D_RenderTarget* target) {
    __real_C3D_FrameDrawOn(target);
    g.stateEmitted = false; // the viewport and scissor are the new target's
}

// A quad over all of the target being drawn on, outside the recorded ones. The state's scene size is the area it covers.
static void gfxCover(GfxState* state, float u0, float v0, float u1, float v1, u32 color) {
    if (g.quads >= GFX_MAX_QUADS || !gfxHasCommandRoom()) {
        g.dropped++;
        return;
    }
    state->blendColorEq = state->blendAlphaEq = GPU_BLEND_ADD;
    state->blendSrc = state->blendSrcAlpha = GPU_ONE;
    state->blendDst = state->blendDstAlpha = GPU_ZERO;
    state->alphaFunc = GPU_ALWAYS;
    GfxVertex* v = &g.vertices[g.buffer][g.quads * 4u];
    float w = state->sceneW, h = state->sceneH;
    gfxVertex(&v[0], 0.0f, 0.0f, u0, v0, color);
    gfxVertex(&v[1], w, 0.0f, u1, v0, color);
    gfxVertex(&v[2], 0.0f, h, u0, v1, color);
    gfxVertex(&v[3], w, h, u1, v1, color);
    GSPGPU_FlushDataCache(v, 4u * sizeof(GfxVertex));
    u32 quad = g.quads++;
    if (g.flushed == quad) g.flushed = g.quads;
    gfxEmitState(state, 0.0f);
    gfxDrawQuads(quad, 1u);
}

// citro3d's context starts with its GX command queue (32 entries; a full one is a panic).
extern gxCmdQueue_s __C3D_Context;
// A frame still adds its last command list and up to three screen transfers.
#define GFX_FILL_QUEUE_LIMIT 22

// A clear is a memory fill (much faster than drawing over the target) while the queue has room: two entries, the list so
// far and the fill. After that it is drawn.
static void gfxClear(C3D_RenderTarget* target, u32 color) {
    if (__C3D_Context.numEntries < GFX_FILL_QUEUE_LIMIT) {
        __real_C3D_FrameSplit(GX_CMDLIST_FLUSH);
        __real_C3D_FrameBufClear(&target->frameBuf, C3D_CLEAR_COLOR, __builtin_bswap32(color), 0);
        return;
    }
    GfxState state;
    memset(&state, 0, sizeof(state));
    state.sceneW = target->frameBuf.width;
    state.sceneH = target->frameBuf.height;
    gfxDrawOn(target);
    gfxCover(&state, 0.0f, 0.0f, 0.0f, 0.0f, color);
}

// Commands [first, end) of one target, for one eye (0 left, 1 right). right: that target's right-eye one, or NULL.
static void gfxRun(u32 first, u32 end, C3D_RenderTarget* target, int eye, C3D_RenderTarget* right) {
    for (u32 i = first; i < end; i++) {
        const GfxCommand* command = &g.commands[i];
        if (command->type == GFX_CMD_CLEAR) {
            C3D_RenderTarget* drawing = eye ? right : target;
            if (command->target == target) {
                gfxClear(drawing, command->clearColor);
            } else if (eye == 0) {
                // Another target's clear: both of its eyes now, as its place in the order is here.
                gfxClear(command->target, command->clearColor);
                C3D_RenderTarget* other = g.mirror ? N3DSEye_target(command->target) : NULL;
                if (other != NULL) gfxClear(other, command->clearColor);
                if (drawing != NULL) gfxDrawOn(drawing);
            }
            continue;
        }
        if (!gfxHasCommandRoom()) {
            g.dropped += command->quadCount;
            continue;
        }
        float dx = right != NULL ? (float) (eye ? command->state.shift : -command->state.shift) : 0.0f;
        C3D_Tex eyeTexture;
        if (eye && command->state.textured && N3DSEye_texture(command->state.tex.data, &eyeTexture)) {
            GfxState state = command->state;
            eyeTexture.param = state.tex.param;
            state.tex = eyeTexture;
            gfxEmitState(&state, dx);
        } else {
            gfxEmitState(&command->state, dx);
        }
        gfxDrawQuads(command->firstQuad, command->quadCount);
    }
}

// A new right-eye target starts as the left one is: the whole texture, drawn 1:1.
static void gfxCopy(const C3D_Tex* from, C3D_RenderTarget* to) {
    GfxState state;
    memset(&state, 0, sizeof(state));
    state.tex = *from;
    state.tex.param = 0; // nearest, clamped
    state.textured = 1;
    state.sceneW = from->width;
    state.sceneH = from->height;
    gfxDrawOn(to);
    gfxCover(&state, 0.0f, 1.0f, 1.0f, 0.0f, 0xFFFFFFFFu);
}

// The right eye's target for the commands [first, end), or NULL when both eyes see the same.
static C3D_RenderTarget* gfxRightTarget(C3D_RenderTarget* target, u32 first, u32 end) {
    bool wanted = false, draws = false;
    for (u32 i = first; i < end && !wanted; i++) {
        const GfxCommand* command = &g.commands[i];
        if (command->type != GFX_CMD_DRAW) continue;
        draws = true;
        C3D_Tex unused;
        wanted = command->state.shift != 0 ||
            (command->state.textured && N3DSEye_texture(command->state.tex.data, &unused));
    }
    C3D_RenderTarget* right = N3DSEye_target(target);
    if (right == NULL && wanted) {
        const C3D_Tex* from = NULL;
        right = N3DSEye_makeTarget(target, &from);
        if (right != NULL && from != NULL) {
            gfxCopy(from, right);
            gfxDrawOn(target);
        }
    } else if (right != NULL && !wanted && draws && g.commands[first].type == GFX_CMD_CLEAR &&
        g.commands[first].target == target && N3DSEye_drop(target)) {
        right = NULL; // cleared and drawn again the same for both eyes
    }
    return right;
}

void N3DSGfx_submit(void) {
    // (Making a right-eye target can free memory, which may come back here.)
    if (!g.ready || !g.inFrame || g.commandCount == 0 || g.submitting) return;
    g.submitting = true;
    gfxFlushVertices();
    u32 count = g.commandCount;
    for (u32 i = 0; i < count;) {
        if (g.commands[i].type == GFX_CMD_TARGET) {
            g.current = g.commands[i++].target;
            gfxDrawOn(g.current);
        }
        u32 first = i;
        while (i < count && g.commands[i].type != GFX_CMD_TARGET) i++;
        if (i == first) continue;
        C3D_RenderTarget* target = g.current;
        C3D_RenderTarget* right = g.mirror && target != NULL ? gfxRightTarget(target, first, i) : NULL;
        gfxRun(first, i, target, 0, right);
        if (right != NULL) {
            gfxDrawOn(right);
            gfxRun(first, i, target, 1, right);
            gfxDrawOn(target);
        }
    }
    g.commandCount = 0;
    g.submitting = false;
}

bool N3DSGfx_pending(void) {
    return g.commandCount > 0 && !g.submitting;
}

bool N3DSGfx_references(const C3D_RenderTarget* target, const void* textureData) {
    if (g.commandCount == 0) return false;
    if (target != NULL && g.current == target) return true;
    for (u32 i = 0; i < g.commandCount; i++) {
        const GfxCommand* command = &g.commands[i];
        if (command->type != GFX_CMD_DRAW) {
            if (target != NULL && command->target == target) return true;
        } else if (textureData != NULL && command->state.textured && command->state.tex.data == textureData) {
            return true;
        }
    }
    return false;
}

void N3DSGfx_setMirror(bool on) {
    if (on == g.mirror) return;
    N3DSGfx_submit(); // what was recorded is written out as it was meant
    g.mirror = on && g.ready;
}

bool N3DSGfx_mirroring(void) {
    return g.mirror;
}

void N3DSGfx_beginCitro2d(void) {
    if (!g.ready) return;
    N3DSRenderer_gpuSync(); // citro2d draws into the GPU's command buffer itself
    N3DSGfx_submit();
    gfxEmitState(&g.state, 0.0f); // blend, alpha test and scissor as last set
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR); // the screens have no depth buffer
    __real_C2D_SceneSize(g.state.tilt ? g.state.sceneH : g.state.sceneW, g.state.tilt ? g.state.sceneW : g.state.sceneH,
        g.state.tilt);
}

void N3DSGfx_endCitro2d(void) {
    if (!g.ready) return;
    __real_C2D_Flush();
    g.pipelineBound = false;
}

// ===[ Wrapped calls (the others are hooked in n3ds_renderer.c) ]===

// State is recorded with each draw: there is nothing to flush before changing it.
void __wrap_C2D_Flush(void) {
    if (!g.ready) __real_C2D_Flush();
}

void __wrap_C3D_SetScissor(GPU_SCISSORMODE mode, u32 left, u32 top, u32 right, u32 bottom) {
    if (!g.ready) {
        __real_C3D_SetScissor(mode, left, top, right, bottom);
        return;
    }
    g.state.scissorMode = (u8) mode;
    g.state.scissor[0] = left;
    g.state.scissor[1] = top;
    g.state.scissor[2] = right;
    g.state.scissor[3] = bottom;
    g.changed = true;
}

void __wrap_C3D_FrameSplit(u8 flags) {
    N3DSGfx_submit();
    __real_C3D_FrameSplit(flags | GX_CMDLIST_FLUSH);
}

void N3DSRenderer_beforeGxCommand(void); // n3ds_renderer.c

// citro3d's own GX work splits the command list itself, out of the wrap's reach: what was recorded before it goes first.
void __wrap_C3D_FrameBufClear(C3D_FrameBuf* frameBuf, C3D_ClearBits clearBits, u32 clearColor, u32 clearDepth) {
    N3DSRenderer_beforeGxCommand();
    __real_C3D_FrameBufClear(frameBuf, clearBits, clearColor, clearDepth);
}

void __wrap_C3D_SyncDisplayTransfer(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 flags) {
    N3DSRenderer_beforeGxCommand();
    __real_C3D_SyncDisplayTransfer(inadr, indim, outadr, outdim, flags);
}

void __wrap_C3D_SyncTextureCopy(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 size, u32 flags) {
    N3DSRenderer_beforeGxCommand();
    __real_C3D_SyncTextureCopy(inadr, indim, outadr, outdim, size, flags);
}

void __wrap_C3D_SyncMemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e,
    u16 control1) {
    N3DSRenderer_beforeGxCommand();
    __real_C3D_SyncMemoryFill(buf0a, buf0v, buf0e, control0, buf1a, buf1v, buf1e, control1);
}

bool __wrap_C3D_FrameBegin(u8 flags) {
    bool __real_C3D_FrameBegin(u8 flags);
    bool begun = __real_C3D_FrameBegin(flags);
    if (begun) g.inFrame = true;
    return begun;
}

void __wrap_C3D_FrameEnd(u8 flags) {
    N3DSGfx_submit();
    __real_C3D_FrameEnd(flags);
    g.inFrame = false;
    if (!g.ready) return;
    g.stats.quads = g.quads;
    g.stats.batches = g.batches;
    g.stats.dropped = g.dropped;
    if (g.dropped > 0) {
        static u32 logged = 0;
        if (logged++ < 8u) logWarn("N3DS gfx: %lu quads were not drawn: over the %u a frame holds, or no GPU command room\n",
            (unsigned long) g.dropped, (unsigned) GFX_MAX_QUADS);
    }
    // The GPU reads this buffer until the next frame but one begins.
    g.buffer ^= 1u;
    g.quads = 0;
    g.flushed = 0;
    g.batches = 0;
    g.dropped = 0;
    g.pipelineBound = false;
    g.current = NULL;
}
