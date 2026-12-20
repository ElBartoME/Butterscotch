// Natives for the effect objects that fill a room by the hundred (included by n3ds_am2r_native.c): the water bubbles
// and the fading afterimages, and Serris's segments. Serris's charge spawns up to two bubbles per segment per step and
// an afterimage per segment every third step; the interpreter spent most of two frames on them (New 3DS).

VAR(fadeout); VAR(eris); VAR(fadespeed); VAR(additive); VAR(subtractive); VAR(white); VAR(drawtwice);
VAR(statetime); VAR(boosting);
VAR(mysurf); VAR(y_bottom); VAR(y_top); VAR(THETA); VAR(FREQ); VAR(AMP); VAR(xx);
GVAR(wave_height);
GVAR(waterlevel); GVAR(wateroffset);
VAR(yoffset); VAR(xoffset); VAR(bg); VAR(spr_alpha);
VAR(bgno); VAR(bgid); VAR(tile); VAR(xratio); VAR(yratio); VAR(yoff); VAR(xscale); VAR(yscale); VAR(alpha);
static BuiltinFunc gDrawBackgroundTiledExt;
static int32_t gBgScreenGuide = -1, gBgA5Outside = -1, gBgA7Cave = -1;

static int16_t b_image_alpha = -1, b_hspeed = -1, b_vspeed = -1, b_speed = -1, b_visible = -1, b_view_wview = -1,
    b_view_hview = -1;
static BuiltinFunc gInstanceDestroy, gDrawSelf, gDrawSetBlendModeExt, gSurfaceExists, gDrawSurfacePartExt;
static int32_t gObjErisHead = -1;

// Serris's charge bubbles (oLBubble with eris set) are 4x4 dots, several hundred at once, and each costs a whole
// instance. One in every gClusterSize is kept and drawn as one image of that many dots; the others are destroyed on
// their first step. The kept ones are marked in the high byte of image_blend (variant + 1), which drawing ignores.
#define CLUSTER_MAX 4
#define CLUSTER_VARIANTS 4
#define CLUSTER_CELL 24
static int32_t gObjLBubble = -1;
static int32_t gClusterSize = CLUSTER_MAX;
static uint32_t gClusterCount;
static int32_t gClusterSurf = -1, gClusterSprite = -1, gClusterSurfSize;
static BuiltinFunc gSurfaceCreate, gSurfaceSetTarget, gSurfaceResetTarget, gSurfaceFree, gDrawClearAlpha,
    gDrawSpriteExt, gDrawEnableAlphaBlend;
// Where each dot of a cluster sits from its centre, and the sprite frame; dots never overlap.
static const int8_t gClusterDots[CLUSTER_VARIANTS][CLUSTER_MAX][3] = {
    { { -3, 5, 0 }, { 1, -8, 1 }, { -8, -4, 0 }, { 7, 2, 1 } },
    { { 2, 7, 0 }, { -6, -8, 0 }, { 6, -3, 1 }, { -9, 3, 1 } },
    { { -1, -1, 0 }, { -9, -7, 1 }, { 6, 6, 0 }, { 5, -8, 1 } },
    { { 4, -1, 0 }, { -7, 6, 1 }, { -5, -3, 0 }, { 3, -9, 1 } },
};

// Resolves what these natives use; false if the game has no such builtin (then none of them is installed).
static bool fxInit(void) {
    b_image_alpha = VMBuiltins_resolveBuiltinVarId("image_alpha");
    b_hspeed = VMBuiltins_resolveBuiltinVarId("hspeed");
    b_vspeed = VMBuiltins_resolveBuiltinVarId("vspeed");
    b_speed = VMBuiltins_resolveBuiltinVarId("speed");
    b_visible = VMBuiltins_resolveBuiltinVarId("visible");
    b_view_wview = VMBuiltins_resolveBuiltinVarId("view_wview");
    b_view_hview = VMBuiltins_resolveBuiltinVarId("view_hview");
    gInstanceDestroy = builtin("instance_destroy");
    gDrawSelf = builtin("draw_self");
    gDrawSetBlendModeExt = builtin("draw_set_blend_mode_ext");
    gSurfaceExists = builtin("surface_exists");
    gDrawSurfacePartExt = builtin("draw_surface_part_ext");
    gSurfaceCreate = builtin("surface_create");
    gSurfaceSetTarget = builtin("surface_set_target");
    gSurfaceResetTarget = builtin("surface_reset_target");
    gSurfaceFree = builtin("surface_free");
    gDrawClearAlpha = builtin("draw_clear_alpha");
    gDrawSpriteExt = builtin("draw_sprite_ext");
    gDrawEnableAlphaBlend = builtin("draw_enable_alphablend");
    gObjLBubble = N3DSGml_objectIndex("oLBubble");
    if (gSurfaceCreate == NULL || gSurfaceSetTarget == NULL || gSurfaceResetTarget == NULL || gSurfaceFree == NULL ||
        gDrawClearAlpha == NULL || gDrawSpriteExt == NULL || gDrawEnableAlphaBlend == NULL) {
        gClusterSize = 1;
    }
    gObjErisHead = N3DSGml_objectIndex("oErisHead");
    gDrawBackgroundTiledExt = builtin("draw_background_tiled_ext");
    gBgScreenGuide = N3DSGml_backgroundIndex("bgScreenGuide");
    gBgA5Outside = N3DSGml_backgroundIndex("bgA5Outside");
    gBgA7Cave = N3DSGml_backgroundIndex("bgA7Cave");
    Var* vars[] = { &v_fadeout, &v_eris, &v_fadespeed, &v_additive, &v_subtractive, &v_white, &v_drawtwice, &v_statetime,
        &v_boosting, &v_waterlevel, &v_wateroffset, &v_mysurf, &v_y_bottom, &v_y_top, &v_THETA, &v_FREQ, &v_AMP, &v_xx,
        &v_wave_height, &v_bgno, &v_bgid, &v_tile, &v_xratio, &v_yratio, &v_yoff, &v_xscale, &v_yscale, &v_alpha };
    for (size_t k = 0; k < sizeof(vars) / sizeof(vars[0]); k++) resolveVar(vars[k]);
    return b_image_alpha >= 0 && b_hspeed >= 0 && b_vspeed >= 0 && b_speed >= 0 && b_visible >= 0 && b_view_wview >= 0 &&
        b_view_hview >= 0 && gInstanceDestroy != NULL && gDrawSelf != NULL && gDrawSetBlendModeExt != NULL && gSurfaceExists != NULL &&
        gDrawSurfacePartExt != NULL;
}

static inline void setBuiltin(Instance* self, int16_t id, const char* name, GMLReal value) {
    VMBuiltins_setVariable(N.vm, self, id, name, R(value), -1);
}

static GMLReal view0(Instance* self, int16_t id, const char* name) {
    RValue r = VMBuiltins_getVariable(N.vm, self, id, name, 0);
    GMLReal v = RValue_toReal(r);
    RValue_free(&r);
    return v;
}


// oLBubble End Step: visible = 1.
static bool native_oLBubble_Step_1(MAYBE_UNUSED Runner* runner, Instance* self) {
    setBuiltin(self, b_visible, "visible", 1);
    return true;
}

// oLBubble Step: fade out (or start to, at the water line), slow down, and off the view hide, and go away while the
// game is under 60 fps.
static bool native_oLBubble_Step_0(Runner* runner, Instance* self) {
    GMLReal fadeout, eris, level = 0, offset = 0, wide;
    Instance* control = VM_findInstanceByTarget(N.vm, N.objControl);
    if (!num(self, &v_fadeout, &fadeout) || !num(self, &v_eris, &eris) || control == NULL ||
        !num(control, &v_widescreen_space, &wide)) {
        return false;
    }
    if (!truthy(fadeout) && (!globalNum(&v_waterlevel, &level) || !globalNum(&v_wateroffset, &offset))) return false;

    if (gClusterSize > 1 && truthy(eris) && (self->imageBlend >> 24) == 0) {
        uint32_t n = gClusterCount++;
        if (n % (uint32_t) gClusterSize != 0) {
            callVoid(gInstanceDestroy, NULL, 0);
            return true;
        }
        self->imageBlend |= (n / (uint32_t) gClusterSize % CLUSTER_VARIANTS + 1) << 24;
    }

    if (truthy(fadeout)) {
        setBuiltin(self, b_image_alpha, "image_alpha", (GMLReal) self->imageAlpha - (GMLReal) 0.1);
        // (The game's code goes on after destroying itself.)
        if (gmlCmp(self->imageAlpha, 0) <= 0) callVoid(gInstanceDestroy, NULL, 0);
    } else if (gmlCmp(self->y, level + offset + 10) < 0) {
        setNum(self, &v_fadeout, 1);
    }
    if (!num(self, &v_eris, &eris)) return true;
    if (!truthy(eris)) {
        if (gmlCmp(self->hspeed, 0) != 0) setBuiltin(self, b_hspeed, "hspeed", (GMLReal) self->hspeed * (GMLReal) 0.9);
        if (gmlCmp(self->vspeed, -1) > 0) setBuiltin(self, b_vspeed, "vspeed", (GMLReal) self->vspeed - (GMLReal) 0.02);
        if (gmlCmp(self->vspeed, 2) > 0) setBuiltin(self, b_vspeed, "vspeed", 2);
    } else {
        // lerp(speed, 0, 0.05)
        GMLReal speed = self->speed;
        setBuiltin(self, b_speed, "speed", speed + (0 - speed) * (GMLReal) 0.05);
    }
    bool out = gmlCmp(self->x, view0(self, b_view_xview, "view_xview") - wide / 2) < 0 ||
        gmlCmp(self->x, view0(self, b_view_xview, "view_xview") + view0(self, b_view_wview, "view_wview") + wide / 2) > 0 ||
        gmlCmp(self->y, view0(self, b_view_yview, "view_yview")) < 0 ||
        gmlCmp(self->y, view0(self, b_view_yview, "view_yview") + view0(self, b_view_hview, "view_hview")) > 0;
    if (out) {
        setBuiltin(self, b_visible, "visible", 0);
        if (gmlCmp((GMLReal) runner->fpsReal, 60) < 0) callVoid(gInstanceDestroy, NULL, 0);
    }
    return true;
}

// oFXTrail Step: image_alpha -= fadespeed, gone at 0.
static bool native_oFXTrail_Step_0(MAYBE_UNUSED Runner* runner, Instance* self) {
    GMLReal fadespeed = 0;
    if (gmlCmp(self->imageAlpha, 0) > 0) {
        if (!num(self, &v_fadespeed, &fadespeed)) return false;
        setBuiltin(self, b_image_alpha, "image_alpha", (GMLReal) self->imageAlpha - fadespeed);
    } else {
        callVoid(gInstanceDestroy, NULL, 0);
    }
    return true;
}

static void drawSelfExt(Instance* self, GMLReal colour, GMLReal alpha) {
    drawSpriteExt(self->spriteIndex, -1, self->x, self->y, self->imageXscale, self->imageYscale, self->imageAngle, colour, alpha);
}

// oFXTrail Draw: the faded copy, in the blend mode its flags ask for (additive 2: drawn twice).
static bool native_oFXTrail_Draw_0(MAYBE_UNUSED Runner* runner, Instance* self) {
    GMLReal additive, subtractive, white, drawtwice;
    if (!num(self, &v_additive, &additive) || !num(self, &v_subtractive, &subtractive) || !num(self, &v_white, &white) ||
        !num(self, &v_drawtwice, &drawtwice)) {
        return false;
    }
    if (gmlCmp(additive, 0) > 0) {
        if (gmlCmp(additive, 1) == 0) blendMode(1);
        if (gmlCmp(additive, 2) == 0) {
            blendMode(1);
            setNum(self, &v_drawtwice, 1);
            drawtwice = 1;
        }
    }
    if (gmlCmp(subtractive, 0) > 0 && gmlCmp(subtractive, 1) == 0) blendMode(3);
    if (gmlCmp(white, 0) > 0 && gmlCmp(white, 1) == 0) {
        RValue a[2] = { R(2), R(2) };
        callVoid(gDrawSetBlendModeExt, a, 2);
    }
    drawSelfExt(self, (GMLReal) self->imageBlend, self->imageAlpha);
    if (truthy(drawtwice)) drawSelfExt(self, (GMLReal) self->imageBlend, self->imageAlpha);
    blendMode(0);
    return true;
}

// oErisSegment Draw: the segment, an additive flash (hit, or about to thaw), and while Serris charges an additive
// glow in colours that cycle with the head's fxtimer.
static bool native_oErisSegment_Draw_0(MAYBE_UNUSED Runner* runner, Instance* self) {
    GMLReal flashing, state, statetime = 0, boosting, fxtimer = 0;
    Instance* head = gObjErisHead >= 0 ? VM_findInstanceByTarget(N.vm, gObjErisHead) : NULL;
    if (head == NULL || !num(self, &v_flashing, &flashing) || !num(self, &v_state, &state) ||
        !num(head, &v_boosting, &boosting)) {
        return false;
    }
    if (gmlCmp(state, 1) == 0 && !num(self, &v_statetime, &statetime)) return false;
    if (truthy(boosting) && !num(head, &v_fxtimer, &fxtimer)) return false;

    callVoid(gDrawSelf, NULL, 0);
    if (gmlCmp(flashing, 0) > 0 || (gmlCmp(state, 1) == 0 && gmlCmp(statetime, 240) > 0)) {
        blendMode(1);
        for (int32_t k = 0; k < 2; k++) drawSelfExt(self, -1, flashing * (GMLReal) 0.1);
        blendMode(0);
    }
    if (!truthy(boosting)) return true;
    blendMode(1);
    if (gmlCmp(fxtimer, 0) == 0 || gmlCmp(fxtimer, 1) == 0) drawSelfExt(self, 32768, (GMLReal) 1.1 + fxtimer * (GMLReal) 0.2);
    if (gmlCmp(fxtimer, 2) == 0 || gmlCmp(fxtimer, 3) == 0) {
        for (int32_t k = 0; k < 2; k++) {
            drawSelfExt(self, 65535, 1);
            drawSelfExt(self, 16777215, 1);
        }
    }
    if (gmlCmp(fxtimer, 4) == 0 || gmlCmp(fxtimer, 5) == 0) {
        for (int32_t k = 0; k < 2; k++) drawSelfExt(self, 255, 1);
    }
    blendMode(0);
    return true;
}

// draw_surface_part_ext(surf, 0, top, width, height, x, y, 1, 1, -1, 0.2)
static void ripplePart(RValue surf, GMLReal top, GMLReal width, GMLReal height, GMLReal x, GMLReal y) {
    RValue a[11] = { surf, R(0), R(top), R(width), R(height), R(x), R(y), R(1), R(1), R(-1), R((GMLReal) 0.2) };
    a[0].ownsReference = false;
    callVoid(gDrawSurfacePartExt, a, 11);
}

// Rows of the ripple that land on the same pixels are drawn as one strip.
typedef struct { GMLReal top, height, x; } RippleRun;

static void rippleFlush(RippleRun* run, RValue surf, GMLReal width, GMLReal viewX, GMLReal viewY) {
    if (run->height > 0) ripplePart(surf, run->top, width, run->height, viewX + run->x, viewY + run->top);
    run->height = 0;
}

// oWaterFXV2 Draw, the water / lava ripple: the screen below the surface drawn again over itself at 20%, in strips
// shifted by a sine. A strip is wave_height pixels tall: 1 at 60 fps (240 draws, which the interpreter was too slow
// for), taller as the frame rate drops. Without texture filtering a strip lands on whole pixels, so neighbours with the
// same rounded shift are one draw (a dozen or so instead of 240) and the picture is the same.
static bool native_oWaterFXV2_Draw_0(Runner* runner, Instance* self) {
    GMLReal yBottom, yTop, theta, freq, amp, waveHeight, wide;
    Instance* control = VM_findInstanceByTarget(N.vm, N.objControl);
    RValue* surfSlot = varSlot(self, &v_mysurf);
    if (surfSlot == NULL || control == NULL || !num(control, &v_widescreen_space, &wide) || !num(self, &v_y_bottom, &yBottom) ||
        !num(self, &v_y_top, &yTop) || !num(self, &v_THETA, &theta) || !num(self, &v_FREQ, &freq) || !num(self, &v_AMP, &amp) ||
        !globalNum(&v_wave_height, &waveHeight)) {
        return false;
    }
    RValue surf = *surfSlot;
    surf.ownsReference = false;
    RValue exists = gSurfaceExists(N.vm, &surf, 1);
    bool there = truthy(RValue_toReal(exists));
    RValue_free(&exists);
    if (!there) return true;

    // global.wave_height = max(round(lerp(wave_height, floor((60 - (fps - 1)) ^^ 1.5), 0.1)) - 1, 1), the xor on int64s
    GMLReal want = (GMLReal) ((int64_t) ((GMLReal) 60 - ((GMLReal) runner->fps - 1)) ^ (int64_t) 1.5);
    waveHeight = GMLReal_fmax(GMLReal_bankersRound(waveHeight + (want - waveHeight) * (GMLReal) 0.1) - 1, 1);
    setNum(globalScope(), &v_wave_height, waveHeight);
    GMLReal heightTop = GMLReal_fmin(yBottom - yTop, waveHeight);

    GMLReal viewX = view0(self, b_view_xview, "view_xview"), viewY = view0(self, b_view_yview, "view_yview");
    GMLReal viewW = view0(self, b_view_wview, "view_wview"), viewH = view0(self, b_view_hview, "view_hview");
    if (gmlCmp(viewY + viewH, self->y) < 0) return true;
    GMLReal width = viewW + wide, left = wide / 2, xx = 0;
    bool merge = runner->renderer != NULL && !runner->renderer->texFilter;
    RippleRun run = { 0, 0, 0 };
    for (GMLReal yy = 0; gmlCmp(yy, 240) < 0; yy += waveHeight) {
        xx = amp * GMLReal_sin(theta + freq * yy / yBottom);
        if (gmlCmp(yy, yTop) >= 0) {
            GMLReal shift = xx - left;
            if (merge) shift = (GMLReal) ceil((double) shift - 0.5); // the pixel the GPU's sampling rounds to
            if (run.height > 0 && (shift != run.x || run.top + run.height != yy)) rippleFlush(&run, surf, width, viewX, viewY);
            if (run.height == 0) { run.top = yy; run.x = shift; }
            run.height += waveHeight;
            if (!merge) rippleFlush(&run, surf, width, viewX, viewY);
            if (gmlCmp(yy - yTop, waveHeight) < 0) ripplePart(surf, yTop, width, yy - yTop, viewX + xx - left, viewY + yTop);
        }
        setNum(self, &v_yy, yy + waveHeight);
    }
    rippleFlush(&run, surf, width, viewX, viewY);
    setNum(self, &v_xx, xx);
    if (gmlCmp(heightTop, waveHeight) < 0) ripplePart(surf, yTop, width, heightTop, viewX + xx - left, self->y);
    return true;
}

// oWater Draw: the blue wash below the water line and the surface tiles along it, one 32-px background per column.
// The game's code walks every column of the room (a 3200-px room: 100 iterations of nine instructions or so, 3800
// instructions a frame, 1.8 ms on the New 3DS) and draws the dozen or so that are in view; this checks the same
// conditions in C.
static bool native_oWater_Draw_0(Runner* runner, Instance* self) {
    GMLReal waterlevel, yoffset, xoffset, bg, sprAlpha, wide, widescreen;
    Instance* control = VM_findInstanceByTarget(N.vm, N.objControl);
    if (runner->currentRoom == NULL || control == NULL || !globalNum(&v_waterlevel, &waterlevel) ||
        !num(self, &v_yoffset, &yoffset) || !num(self, &v_xoffset, &xoffset) || !num(self, &v_bg, &bg) ||
        !num(self, &v_spr_alpha, &sprAlpha) || !num(self, &v_widescreen_space, &wide) || !num(self, &v_widescreen, &widescreen)) {
        return false;
    }
    GMLReal viewX = view0(self, b_view_xview, "view_xview"), viewY = view0(self, b_view_yview, "view_yview");
    GMLReal viewH = view0(self, b_view_hview, "view_hview");
    if (gmlCmp(viewY + viewH, waterlevel + yoffset) < 0) return true;

    RValue colour[1] = { R(10 + 10 * 256 + 80 * 65536) }; // make_colour_rgb(10, 10, 80)
    callVoid(N.drawSetColor, colour, 1);
    blendMode(1);
    RValue rect[5] = { R(viewX - wide / 2), R(waterlevel + yoffset), R(viewX + 320 + wide / 2), R(viewY + 250), R(0) };
    callVoid(N.drawRectangle, rect, 5);

    // repeat ((room_width / 32) + 1 + (4*widescreen)): the count is cut to a whole number
    int32_t count = (int32_t) ((GMLReal) runner->currentRoom->width / 32 + 1 + 4 * widescreen);
    bool below = gmlCmp(waterlevel + yoffset + 224, viewY) > 0;
    int32_t i = 0;
    for (; i < count; i++) {
        GMLReal col = (GMLReal) i * 32;
        if (!below || gmlCmp(col, viewX - 33 - wide / 2) < 0 || gmlCmp(col, viewX + 360 + wide) >= 0) continue;
        RValue a[8] = { R(bg), R(self->x + col + xoffset - wide / 2), R(waterlevel + yoffset), R(1), R(1), R(0), R(-1), R(sprAlpha) };
        callVoid(N.drawBackgroundExt, a, 8);
    }
    setNum(self, &v_i, (GMLReal) i);
    blendMode(0);
    return true;
}

// self.<array>[i] as a number (the arrays oBackground keeps its layers in).
static bool arrayNum(Instance* self, const Var* v, int32_t i, GMLReal* out) {
    RValue* slot = varSlot(self, v);
    if (slot == NULL || slot->type != RVALUE_ARRAY || slot->array == NULL) return false;
    RValue e = GMLArray_get(slot->array, i);
    if (!isNumber(&e)) return false;
    *out = RValue_toReal(e);
    return true;
}

// oBackground Draw: the parallax layers, each at the view's position times its ratio. The same calls the game's code
// makes, minus the interpreter (about 0.7 ms a frame in a room with a dozen layers).
static bool native_oBackground_Draw_0(MAYBE_UNUSED Runner* runner, Instance* self) {
    enum { MAX_LAYERS = 16 };
    GMLReal bgno, wide;
    Instance* control = VM_findInstanceByTarget(N.vm, N.objControl);
    if (control == NULL || gDrawBackgroundTiledExt == NULL || gBgScreenGuide < 0 || gBgA5Outside < 0 || gBgA7Cave < 0 ||
        !num(self, &v_bgno, &bgno) || !num(control, &v_widescreen, &wide) || bgno < 0 || bgno > MAX_LAYERS) {
        return false;
    }
    int32_t count = (int32_t) bgno;
    GMLReal bgid[MAX_LAYERS], tile[MAX_LAYERS], xr[MAX_LAYERS], yr[MAX_LAYERS], xo[MAX_LAYERS], yo[MAX_LAYERS], xs[MAX_LAYERS],
        ys[MAX_LAYERS], al[MAX_LAYERS];
    for (int32_t i = 0; i < count; i++) {
        if (!arrayNum(self, &v_bgid, i, &bgid[i]) || !arrayNum(self, &v_tile, i, &tile[i]) ||
            !arrayNum(self, &v_xratio, i, &xr[i]) || !arrayNum(self, &v_yratio, i, &yr[i]) ||
            !arrayNum(self, &v_xoff, i, &xo[i]) || !arrayNum(self, &v_yoff, i, &yo[i]) ||
            !arrayNum(self, &v_xscale, i, &xs[i]) || !arrayNum(self, &v_yscale, i, &ys[i]) ||
            !arrayNum(self, &v_alpha, i, &al[i])) {
            return false;
        }
    }
    bool widescreen = truthy(wide);
    int32_t viewIndex = widescreen ? 1 : 0;
    GMLReal vx = RValue_toReal(VMBuiltins_getVariable(N.vm, self, b_view_xview, "view_xview", viewIndex));
    GMLReal vy = RValue_toReal(VMBuiltins_getVariable(N.vm, self, b_view_yview, "view_yview", viewIndex));
    for (int32_t i = 0; i < count; i++) {
        if (gmlCmp(bgid[i], (GMLReal) gBgScreenGuide) == 0) continue;
        GMLReal xoffw = 0;
        if (!widescreen) {
            if (gmlCmp(tile[i], 1) == 0) {
                if (gmlCmp(bgid[i], (GMLReal) gBgA5Outside) == 0) xoffw = -64;
            } else if (gmlCmp(bgid[i], (GMLReal) gBgA7Cave) == 0) {
                xoffw = -48;
            }
        }
        GMLReal x = GMLReal_floor(vx * xr[i] + xo[i] + xoffw);
        GMLReal y = GMLReal_floor(vy * yr[i] + yo[i]);
        if (gmlCmp(tile[i], 1) == 0) {
            RValue a[7] = { R(bgid[i]), R(x), R(y), R(xs[i]), R(ys[i]), R(-1), R(al[i]) };
            callVoid(gDrawBackgroundTiledExt, a, 7);
        } else {
            RValue a[8] = { R(bgid[i]), R(x), R(y), R(xs[i]), R(ys[i]), R(0), R(-1), R(al[i]) };
            callVoid(N.drawBackgroundExt, a, 8);
        }
    }
    setNum(self, &v_i, bgno);
    return true;
}

static void spriteAt(int32_t sprite, int32_t frame, GMLReal x, GMLReal y) {
    RValue a[9] = { R(sprite), R(frame), R(x), R(y), R(1), R(1), R(0), R(0xFFFFFF), R(1) };
    callVoid(gDrawSpriteExt, a, 9);
}

// The cluster images, side by side in one small surface: made on first use and again if it is lost.
static bool clusterSurface(Runner* runner, int32_t sprite) {
    Renderer* renderer = runner->renderer;
    if (gClusterSurf >= 0 && gClusterSprite == sprite && gClusterSurfSize == gClusterSize &&
        Renderer_surfaceExists(renderer, gClusterSurf)) {
        return true;
    }
    if (gClusterSurf >= 0 && Renderer_surfaceExists(renderer, gClusterSurf)) {
        RValue old = R(gClusterSurf);
        callVoid(gSurfaceFree, &old, 1);
    }
    RValue size[2] = { R(CLUSTER_CELL * CLUSTER_VARIANTS), R(CLUSTER_CELL) };
    RValue made = gSurfaceCreate(N.vm, size, 2);
    gClusterSurf = (int32_t) RValue_toReal(made);
    RValue_free(&made);
    if (gClusterSurf < 0) return false;
    RValue target = R(gClusterSurf);
    callVoid(gSurfaceSetTarget, &target, 1);
    RValue clear[2] = { R(0), R(0) };
    callVoid(gDrawClearAlpha, clear, 2);
    RValue blend = R(0); // the dots' own pixels, alpha and all
    callVoid(gDrawEnableAlphaBlend, &blend, 1);
    for (int32_t v = 0; v < CLUSTER_VARIANTS; v++) {
        for (int32_t k = 0; k < gClusterSize; k++) {
            const int8_t* dot = gClusterDots[v][k];
            spriteAt(sprite, dot[2], v * CLUSTER_CELL + CLUSTER_CELL / 2 + dot[0], CLUSTER_CELL / 2 + dot[1]);
        }
    }
    blend = R(1);
    callVoid(gDrawEnableAlphaBlend, &blend, 1);
    callVoid(gSurfaceResetTarget, NULL, 0);
    gClusterSprite = sprite;
    gClusterSurfSize = gClusterSize;
    return true;
}
