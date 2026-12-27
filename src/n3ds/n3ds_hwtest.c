// The hardware test hooks (-DN3DS_HWLINK=<ctr-hwtest checkout>), test builds only: never in a release.
// The link, crash and hang handling, frame metrics and screenshots come from ctr-hwtest (console/hwtarget.h); this file
// connects it to the game: the script commands, the status fields and the GPU command buffer's use.
// A test build reads the game files from the player's folder and writes (saves, options, log) only below
// sdmc:/3ds/hwtest/<game>/.
#ifdef N3DS_HWTEST

#include "n3ds_hwtest.h"

#include "n3ds_am2r_native.h"
#include "n3ds_gml.h"
#include "n3ds_input.h"
#include "../log.h"
#include "n3ds_renderer.h"
#include "n3ds_screen.h"
#ifdef N3DS_ENABLE_AUDIO
#include "n3ds_audio_system.h"
#endif

#include "../gml_array.h"
#include "../runner.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hwtarget.c"

#define N3DS_HWTEST_LINES 64
#define N3DS_HWTEST_LINE 96
#define N3DS_HWTEST_WAIT_FRAMES 3600
// show_all_map's range: global.dmap[0..80, 0..80].
#define N3DS_HWTEST_MAP_CELLS 81

typedef enum { HWSTEP_IDLE, HWSTEP_HOLD, HWSTEP_ROOM, HWSTEP_GAME } N3DSHwtestStep;

static struct {
    char lines[N3DS_HWTEST_LINES][N3DS_HWTEST_LINE];
    uint32_t head, tail;
    N3DSHwtestStep step;
    int32_t frames; // left to hold, or to wait at most
    u32 keys;
    bool touch;
    int32_t touchX, touchY;
    char room[48];
    Runner* runner;
    u32 cmdWords, cmdWordsMax, cmdSize;
    bool god, profile, frozen;
    int32_t cull[4], culls;
    // "mark" ... "report": frame times over exactly that stretch of the script.
    u64 markTick, lastTick;
    int32_t marked, over[2];
    double sum[4], worst;
} gHw;

static bool N3DSHwtest_inGame(void) {
    return gHw.runner != NULL && N3DSGml_anyInstance(N3DSGml_objectIndex("oCharacter")) != NULL;
}

static const char* N3DSHwtest_room(void) {
    return gHw.runner != NULL && gHw.runner->currentRoom != NULL && gHw.runner->currentRoom->name != NULL
        ? gHw.runner->currentRoom->name : "-";
}

static void N3DSHwtest_fields(char* out, size_t n) {
    snprintf(out, n, "room=%s\ningame=%d\ncmd_words=%lu\ncmd_words_max=%lu\ncmd_words_size=%lu\n", N3DSHwtest_room(),
        N3DSHwtest_inGame() ? 1 : 0, (unsigned long) gHw.cmdWords, (unsigned long) gHw.cmdWordsMax, (unsigned long) gHw.cmdSize);
}

static Instance* N3DSHwtest_first(const char* object) {
    int32_t index = N3DSGml_objectIndex(object);
    return index >= 0 ? N3DSGml_anyInstance(index) : NULL;
}

// "dump <object>": position and the boss variables of its first instance, and how many instances the room has.
static void N3DSHwtest_dump(const char* object) {
    static const char* const vars[] = { "state", "hp", "maxhp", "phase", "boostphase", "boosting" };
    char out[256];
    Instance* inst = N3DSHwtest_first(object);
    size_t n = (size_t) snprintf(out, sizeof(out), "hwtest: dump %s instances=%ld", object,
        gHw.runner != NULL ? (long) arrlen(gHw.runner->instances) : 0L);
    if (inst == NULL) {
        snprintf(out + n, sizeof(out) - n, " (none)");
    } else {
        n += (size_t) snprintf(out + n, sizeof(out) - n, " x=%.0f y=%.0f", inst->x, inst->y);
        for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]) && n < sizeof(out); i++) {
            double v = 0.0;
            if (N3DSGml_getVar(inst, vars[i], &v)) n += (size_t) snprintf(out + n, sizeof(out) - n, " %s=%.0f", vars[i], v);
        }
    }
    hwtLog(out);
}

static void N3DSHwtest_beforeExit(void) {
#ifdef N3DS_ENABLE_AUDIO
    N3DSAudio_stopDsp();
#endif
}

void N3DSHwtest_boot(void) {
    static const HwtConfig config = { "am2r", N3DSHwtest_fields, NULL, N3DSHwtest_beforeExit, 0, 30000, 180000 };
    hwtInit(&config);
}

void N3DSHwtest_start(void) {
    hwtStart();
}

static void N3DSHwtest_clear(void) {
    gHw.head = gHw.tail = 0;
    gHw.step = HWSTEP_IDLE;
}

bool N3DSHwtest_frame(void) {
    if (!hwtFrame()) return false;
    if (hwtAborted()) N3DSHwtest_clear();
    char line[N3DS_HWTEST_LINE];
    while (gHw.tail - gHw.head < N3DS_HWTEST_LINES && hwtLine(line, sizeof(line))) {
        snprintf(gHw.lines[gHw.tail++ % N3DS_HWTEST_LINES], N3DS_HWTEST_LINE, "%s", line);
    }
    hwtBusy(gHw.step != HWSTEP_IDLE || gHw.head != gHw.tail);
    return true;
}

static u32 N3DSHwtest_keys(const char* s) {
    static const struct { const char* name; u32 key; } names[] = {
        { "A", KEY_A }, { "B", KEY_B }, { "X", KEY_X }, { "Y", KEY_Y }, { "L", KEY_L }, { "R", KEY_R },
        { "ZL", KEY_ZL }, { "ZR", KEY_ZR }, { "START", KEY_START }, { "SELECT", KEY_SELECT },
        { "UP", KEY_DUP }, { "DOWN", KEY_DDOWN }, { "LEFT", KEY_DLEFT }, { "RIGHT", KEY_DRIGHT },
    };
    u32 keys = 0;
    while (*s != '\0') {
        size_t n = strcspn(s, "+");
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            if (strlen(names[i].name) == n && strncasecmp(s, names[i].name, n) == 0) keys |= names[i].key;
        }
        s += n + (s[n] == '+' ? 1 : 0);
    }
    return keys;
}

// Starts the next script line; commands that take no time run here.
static void N3DSHwtest_next(void) {
    while (gHw.step == HWSTEP_IDLE && gHw.head != gHw.tail) {
        const char* line = gHw.lines[gHw.head++ % N3DS_HWTEST_LINES];
        int frames = 0, x = 0, y = 0;
        char word[48] = "", name[48] = "";
        double value = 0.0;
        gHw.keys = 0;
        gHw.touch = false;
        if (sscanf(line, "touch %d %d %d", &frames, &x, &y) == 3) {
            gHw.step = HWSTEP_HOLD;
            gHw.frames = frames;
            gHw.touch = true;
            gHw.touchX = x;
            gHw.touchY = y;
        } else if (sscanf(line, "waitroom %47s %d", gHw.room, &frames) >= 1) {
            gHw.step = HWSTEP_ROOM;
            gHw.frames = frames > 0 ? frames : N3DS_HWTEST_WAIT_FRAMES;
        } else if (strncmp(line, "waitgame", 8) == 0) {
            gHw.step = HWSTEP_GAME;
            gHw.frames = sscanf(line, "waitgame %d", &frames) == 1 ? frames : N3DS_HWTEST_WAIT_FRAMES;
        } else if (sscanf(line, "goto %47s", word) == 1) {
            int32_t room = N3DSGml_roomIndex(word);
            if (room >= 0 && gHw.runner != NULL) gHw.runner->pendingRoom = room;
            else hwtLog("hwtest: no such room");
        } else if (strcmp(line, "showmap") == 0) {
            for (int32_t i = 0; i < N3DS_HWTEST_MAP_CELLS; i++) {
                for (int32_t j = 0; j < N3DS_HWTEST_MAP_CELLS; j++) N3DSGml_setGlobalElement("dmap", i * GML_LEGACY_ARRAY_STRIDE + j, 1.0);
            }
            hwtLog("hwtest: every map cell explored");
        } else if (sscanf(line, "spawn %47s %d %d", word, &x, &y) == 3) {
            int32_t object = N3DSGml_objectIndex(word);
            if (object >= 0) N3DSGml_create((float) x, (float) y, object);
            else hwtLog("hwtest: no such object");
        } else if (sscanf(line, "place %d %d", &x, &y) == 2) {
            Instance* samus = N3DSHwtest_first("oCharacter");
            if (samus != NULL) {
                samus->x = (float) x;
                samus->y = (float) y;
            }
        } else if (sscanf(line, "setvar %47s %47s %lf", word, name, &value) == 3) {
            Instance* inst = N3DSHwtest_first(word);
            if (inst != NULL) N3DSGml_setVar(inst, name, value);
            else hwtLog("hwtest: no such instance");
        } else if (sscanf(line, "setglobal %47s %d %lf", name, &x, &value) == 3) {
            if (x < 0) N3DSGml_setGlobal(name, value);
            else N3DSGml_setGlobalElement(name, x, value);
        } else if (sscanf(line, "fillglobal %47s %d %d %lf", name, &x, &y, &value) == 4) {
            for (int32_t i = x; i <= y; i++) N3DSGml_setGlobalElement(name, i, value);
        } else if (sscanf(line, "getglobal %47s %d", name, &x) == 2) {
            char out[96];
            if (N3DSGml_getGlobal(name, x, &value)) snprintf(out, sizeof(out), "hwtest: global %s[%d] = %g", name, x, value);
            else snprintf(out, sizeof(out), "hwtest: global %s[%d] not set", name, x);
            hwtLog(out);
        } else if (sscanf(line, "userevent %47s %d", word, &x) == 2) {
            Instance* inst = N3DSHwtest_first(word);
            if (inst != NULL) Runner_executeEvent(gHw.runner, inst, EVENT_OTHER, OTHER_USER0 + x);
            else hwtLog("hwtest: no such instance");
        } else if (sscanf(line, "dump %47s", word) == 1) {
            N3DSHwtest_dump(word);
        } else if (sscanf(line, "destroy %47s", word) == 1) {
            Instance* inst = N3DSHwtest_first(word);
            if (inst != NULL) N3DSGml_destroy(inst);
            else hwtLog("hwtest: no such instance");
        } else if (sscanf(line, "freeze %d", &x) == 1) {
            gHw.frozen = x != 0;
        } else if (strcmp(line, "mark") == 0) {
            gHw.markTick = gHw.lastTick = svcGetSystemTick();
            gHw.marked = gHw.over[0] = gHw.over[1] = 0;
            gHw.sum[0] = gHw.sum[1] = gHw.sum[2] = gHw.sum[3] = gHw.worst = 0.0;
        } else if (sscanf(line, "report %47s", word) == 1) {
            double n = gHw.marked > 0 ? (double) gHw.marked : 1.0;
            double ms = (double) (gHw.lastTick - gHw.markTick) * 1000.0 / (double) SYSCLOCK_ARM11 / n;
            char out[256];
            snprintf(out, sizeof(out), "hwtest: report %s frames=%ld frame=%.2f step=%.2f wait=%.2f draw=%.2f gpu=%.2f over18=%.0f%% over35=%.0f%% worst=%.1f",
                word, (long) gHw.marked, ms, gHw.sum[0] / n, gHw.sum[1] / n, gHw.sum[2] / n, gHw.sum[3] / n,
                100.0 * gHw.over[0] / n, 100.0 * gHw.over[1] / n, gHw.worst);
            hwtLog(out);
        } else if (sscanf(line, "cull %47s", word) == 1) {
            int32_t index = N3DSGml_objectIndex(word);
            if (index < 0) gHw.culls = 0;
            else if (gHw.culls < 4) gHw.cull[gHw.culls++] = index;
        } else if (sscanf(line, "pacing %d", &x) == 1) {
            N3DSRenderer_setPaceLate(x != 0);
        } else if (sscanf(line, "frameskip %d", &x) == 1) {
            N3DS_setFrameskip(x != 0);
        } else if (sscanf(line, "clusters %d", &x) == 1) {
            N3DSAm2rNative_setClusterSize(x);
        } else if (sscanf(line, "natives %d", &x) == 1) {
            N3DSAm2rNative_setEnabled(x != 0);
        } else if (sscanf(line, "slider %lf", &value) == 1) {
            N3DSInput_setSliderOverride((float) value / 100.0f);
        } else if (sscanf(line, "vram %47s", word) == 1 && gHw.runner != NULL) {
            N3DSStereoVramStats v = N3DSRenderer_takeStereoVramStats();
            char out[160];
            snprintf(out, sizeof(out), "hwtest: vram %s 3dframes=%lu flat=%lu right16=%lu minfree=%ldKB", word, (unsigned long) v.frames,
                (unsigned long) v.flat, (unsigned long) v.lowColour, v.frames > 0 ? (long) v.minFreeKb : -1L);
            hwtLog(out);
            logInfo("%s\n", out); // log.txt too: a sweep over many rooms outruns the link's log
            N3DSRenderer_logVramState(gHw.runner->renderer, word);
        } else if (strcmp(line, "profile") == 0) {
            gHw.profile = true;
        } else if (sscanf(line, "god %d", &x) == 1) {
            gHw.god = x != 0;
        } else if (strcmp(line, "resetmax") == 0) {
            gHw.cmdWordsMax = 0;
        } else if (sscanf(line, "%d %47s", &frames, word) == 2) {
            gHw.step = HWSTEP_HOLD;
            gHw.frames = frames;
            gHw.keys = N3DSHwtest_keys(word);
        } else {
            hwtLog("hwtest: unknown script line");
        }
    }
}

void N3DSHwtest_input(Runner* runner, u32* held, bool* touching, int32_t* touchX, int32_t* touchY) {
    gHw.runner = runner;
    if ((gHw.step == HWSTEP_ROOM && strncmp(N3DSHwtest_room(), gHw.room, strlen(gHw.room)) == 0) ||
        (gHw.step == HWSTEP_GAME && N3DSHwtest_inGame())) {
        gHw.step = HWSTEP_IDLE;
    }
    // "god 1": Samus's energy stays full, for sitting through a boss's attacks.
    double maxHealth = 0.0;
    if (gHw.god && N3DSHwtest_inGame() && N3DSGml_getGlobal("maxhealth", -1, &maxHealth)) N3DSGml_setGlobal("playerhealth", maxHealth);
    N3DSHwtest_next();
    if (gHw.step == HWSTEP_IDLE) return;
    if (gHw.step == HWSTEP_HOLD) {
        *held |= gHw.keys;
        if (gHw.touch) {
            *held |= KEY_TOUCH;
            *touching = true;
            *touchX = gHw.touchX;
            *touchY = gHw.touchY;
        }
        if (--gHw.frames <= 0) gHw.step = HWSTEP_IDLE;
    } else if (--gHw.frames <= 0) {
        hwtLog("hwtest: gave up waiting; the rest of the script is dropped");
        N3DSHwtest_clear();
    }
}

void N3DSHwtest_shotPoint(void) {
    // "cull": those objects' instances never reach the drawing (what a frame would cost without them).
    if (gHw.culls > 0 && gHw.runner != NULL) {
        for (int32_t k = 0; k < (int32_t) arrlen(gHw.runner->instances); k++) {
            Instance* inst = gHw.runner->instances[k];
            for (int32_t j = 0; j < gHw.culls; j++) {
                if (inst->active && !inst->destroyed && inst->objectIndex == gHw.cull[j]) N3DSGml_destroy(inst);
            }
        }
    }
    hwtShotPoint();
}

void N3DSHwtest_measure(void) {
    if (gHw.runner != NULL) N3DSRenderer_noteStereoVram(gHw.runner->renderer);
    u32 size = 0, offset = 0;
    GPUCMD_GetBuffer(NULL, &size, &offset);
    gHw.cmdSize = size;
    gHw.cmdWords = offset;
    if (offset > gHw.cmdWordsMax) gHw.cmdWordsMax = offset;
    hwtMetric("cmd_words", (double) offset);
}

void N3DSHwtest_frameTimes(double stepMs, double waitMs, double drawMs, double gpuMs, double flushes, double instances) {
    if (gHw.markTick != 0) {
        u64 now = svcGetSystemTick();
        double ms = (double) (now - gHw.lastTick) * 1000.0 / (double) SYSCLOCK_ARM11;
        gHw.lastTick = now;
        gHw.marked++;
        gHw.over[0] += ms > 18.0;
        gHw.over[1] += ms > 35.0;
        if (ms > gHw.worst) gHw.worst = ms;
        gHw.sum[0] += stepMs; gHw.sum[1] += waitMs; gHw.sum[2] += drawMs; gHw.sum[3] += gpuMs;
    }
    hwtMetric("step_ms", stepMs);
    hwtMetric("wait_ms", waitMs);
    hwtMetric("draw_ms", drawMs);
    hwtMetric("gpu_ms", gpuMs);
    hwtMetric("flushes", flushes);
    hwtMetric("instances", instances);
}

bool N3DSHwtest_frozen(void) {
    return gHw.frozen;
}

bool N3DSHwtest_takeProfileRequest(void) {
    bool wanted = gHw.profile;
    gHw.profile = false;
    return wanted;
}

void N3DSHwtest_frameDone(void) {
    hwtFrameDone();
}

void N3DSHwtest_leaving(void) {
    hwtLeaving();
}

void N3DSHwtest_exit(void) {
    hwtExit();
}

#endif
