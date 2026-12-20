// ===[ Fill counter (build option N3DS_FRAME_PROFILER) ]===
// The 3DS GPU's cost is mostly the pixels it fills, and an emulator doesn't charge for them. So the profiler build
// counts them: every citro2d draw (C2D_DrawImage, C2D_DrawRectangle, C2D_DrawTriangle, wrapped at link time) adds the
// area it covers, clipped to the target, under the thing being drawn (the instance's object, a tile depth, a room
// background) or, outside the views, the frame phase. main.c logs the per-room totals ("Fill:" lines).

#ifdef N3DS_FRAME_PROFILER

#include <3ds.h>
#include <citro2d.h>
#include <math.h>
#include <string.h>

#include "n3ds_prof.h"
#include "../log.h"

int32_t gN3DSFillLabel = N3DS_FILL_NONE;

static float gTargetW = 400.0f, gTargetH = 240.0f;
static bool gTargetScreen = true;
static N3DSFillEntry gEntries[N3DS_FILL_MAX];
static double gScreenPx, gOffscreenPx;
static uint32_t gDraws;
static bool gDumping;
static uint32_t gDumpLines;
static const char* gDumpKind = "";

void __real_C2D_SceneSize(u32 width, u32 height, bool tilt);
bool __real_C2D_DrawImage(C2D_Image img, const C2D_DrawParams* params, const C2D_ImageTint* tint);
bool __real_C2D_DrawRectangle(float x, float y, float z, float w, float h, u32 clr0, u32 clr1, u32 clr2, u32 clr3);
bool __real_C2D_DrawTriangle(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float x2, float y2, u32 clr2, float depth);

void __wrap_C2D_SceneSize(u32 width, u32 height, bool tilt) {
    if (gDumping && gDumpLines < 400) {
        gDumpLines++;
        logInfo("FillDump: -> target %lux%lu%s\n", (unsigned long) width, (unsigned long) height, tilt ? " (screen)" : "");
    }
    // The screens' targets are linked (tilt): their buffers are rotated, 240x400 for the 400x240 top screen.
    gTargetW = (float) (tilt ? height : width);
    gTargetH = (float) (tilt ? width : height);
    gTargetScreen = tilt;
    __real_C2D_SceneSize(width, height, tilt);
}

static int32_t N3DSFill_currentLabel(void) {
    if (gN3DSFillLabel != N3DS_FILL_NONE) return gN3DSFillLabel;
    int zone = gN3DSZoneDepth > 0 && gN3DSZoneDepth <= 64 ? gN3DSZoneStack[gN3DSZoneDepth - 1] : N3DS_ZONE_POST;
    return N3DS_FILL_ZONE(zone);
}

static void N3DSFill_add(float x0, float y0, float x1, float y1, float area) {
    // The bounding box clipped to the target, scaled down to the shape's own area (a triangle is half its box).
    float bw = x1 - x0, bh = y1 - y0;
    if (bw <= 0.0f || bh <= 0.0f || area <= 0.0f) return;
    float cx0 = x0 > 0.0f ? x0 : 0.0f, cy0 = y0 > 0.0f ? y0 : 0.0f;
    float cx1 = x1 < gTargetW ? x1 : gTargetW, cy1 = y1 < gTargetH ? y1 : gTargetH;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    double px = (double) area * (double) ((cx1 - cx0) * (cy1 - cy0)) / (double) (bw * bh);
    if (gTargetScreen) gScreenPx += px;
    else gOffscreenPx += px;
    gDraws++;
    int32_t label = N3DSFill_currentLabel();
    if (gDumping && gDumpLines < 400) {
        gDumpLines++;
        logInfo("FillDump: %s label %ld target %s %.0fx%.0f rect %.0f,%.0f %.0fx%.0f = %.1f kpx\n", gDumpKind, (long) label,
            gTargetScreen ? "screen" : "surface", gTargetW, gTargetH, x0, y0, bw, bh, px / 1000.0);
    }
    uint32_t h = ((uint32_t) label * 2654435761u) % N3DS_FILL_MAX;
    for (uint32_t n = 0; n < N3DS_FILL_MAX; n++, h = (h + 1) % N3DS_FILL_MAX) {
        N3DSFillEntry* e = &gEntries[h];
        if (!e->used) {
            e->used = true;
            e->label = label;
        }
        if (e->label != label) continue;
        if (gTargetScreen) e->screenPx += px;
        else e->offscreenPx += px;
        e->draws++;
        return;
    }
}

void N3DSFill_dumpFrame(bool on) {
    gDumping = on;
    gDumpLines = 0;
}

bool __wrap_C2D_DrawImage(C2D_Image img, const C2D_DrawParams* params, const C2D_ImageTint* tint) {
    gDumpKind = img.tex != NULL ? (img.tex->width >= 256 && img.tex->height >= 256 ? "image(big tex)" : "image") : "image?";
    if (gDumping && img.tex != NULL && gDumpLines < 400) {
        logInfo("FillDump:   tex %ux%u fmt %d %s\n", (unsigned) img.tex->width, (unsigned) img.tex->height, (int) img.tex->fmt,
            ((uintptr_t) img.tex->data >= 0x1F000000u && (uintptr_t) img.tex->data < 0x1F600000u) ? "vram" : "linear");
    }
    if (params != NULL) {
        float w = fabsf(params->pos.w), h = fabsf(params->pos.h);
        float x0 = params->pos.x - params->center.x, y0 = params->pos.y - params->center.y;
        if (params->pos.w < 0.0f) x0 -= w;
        if (params->pos.h < 0.0f) y0 -= h;
        if (params->angle != 0.0f) {
            // Rotated: the box around the circle through the corners, at the true area.
            float r = sqrtf(w * w + h * h);
            float mx = params->pos.x, my = params->pos.y;
            N3DSFill_add(mx - r, my - r, mx + r, my + r, w * h);
        } else {
            N3DSFill_add(x0, y0, x0 + w, y0 + h, w * h);
        }
    }
    return __real_C2D_DrawImage(img, params, tint);
}

bool __wrap_C2D_DrawRectangle(float x, float y, float z, float w, float h, u32 clr0, u32 clr1, u32 clr2, u32 clr3) {
    gDumpKind = "rect";
    float x0 = w < 0.0f ? x + w : x, y0 = h < 0.0f ? y + h : y;
    N3DSFill_add(x0, y0, x0 + fabsf(w), y0 + fabsf(h), fabsf(w * h));
    return __real_C2D_DrawRectangle(x, y, z, w, h, clr0, clr1, clr2, clr3);
}

bool __wrap_C2D_DrawTriangle(float x0, float y0, u32 clr0, float x1, float y1, u32 clr1, float x2, float y2, u32 clr2, float depth) {
    gDumpKind = "triangle";
    float minX = fminf(x0, fminf(x1, x2)), maxX = fmaxf(x0, fmaxf(x1, x2));
    float minY = fminf(y0, fminf(y1, y2)), maxY = fmaxf(y0, fmaxf(y1, y2));
    float area = 0.5f * fabsf((x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0));
    N3DSFill_add(minX, minY, maxX, maxY, area);
    return __real_C2D_DrawTriangle(x0, y0, clr0, x1, y1, clr1, x2, y2, clr2, depth);
}

uint32_t N3DSFill_take(N3DSFillEntry* out, uint32_t max, double* screenPx, double* offscreenPx, uint32_t* draws) {
    *screenPx = gScreenPx;
    *offscreenPx = gOffscreenPx;
    *draws = gDraws;
    uint32_t n = 0;
    for (uint32_t i = 0; i < N3DS_FILL_MAX; i++) {
        if (!gEntries[i].used) continue;
        // Biggest first (insertion into the sorted output).
        double total = gEntries[i].screenPx + gEntries[i].offscreenPx;
        uint32_t at = n < max ? n : max;
        while (at > 0 && out[at - 1].screenPx + out[at - 1].offscreenPx < total) {
            if (at < max) out[at] = out[at - 1];
            at--;
        }
        if (at < max) out[at] = gEntries[i];
        if (n < max) n++;
    }
    memset(gEntries, 0, sizeof(gEntries));
    gScreenPx = gOffscreenPx = 0.0;
    gDraws = 0;
    return n;
}

#else
typedef int N3DSFillUnused; // (an empty file is not valid C)
#endif
