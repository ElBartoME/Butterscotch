#include "../log.h"
#include "n3ds_platform_config.h"

#include <3ds.h>
#include <stdio.h>
#include <string.h>
#ifdef N3DS_HWTEST
#include "hwtarget.h"
#endif

// platformLog for the 3DS: N3DS_SD_DIR "log.txt", each line stamped with seconds since start.
// Also sent to svcOutputDebugString (shown by Azahar / GDB).
// Each flush is an SD write (milliseconds), so lines are flushed at most once a second (N3DSLog_tick, every frame) or
// right away for errors; and a warning logged over and over (inside a loop) stops after a few dozen times.

#define N3DS_LOG_FLUSH_INTERVAL_MS 1000u
#define N3DS_LOG_REPEAT_LIMIT 32u
#define N3DS_LOG_REPEAT_SLOTS 64

static FILE* gLogFile = NULL;
static u64 gLogStartMs = 0;
static bool gAtLineStart = true;
static bool gLogDirty = false;
static u64 gLastFlushMs = 0;
static LightLock gLogLock; // the pending lines
static LightLock gFileLock; // the file (taken before gLogLock)
static bool gLogReady = false;

#define N3DS_LOG_BUFFER 16384u
static char gBuffers[2][N3DS_LOG_BUFFER];
static char* gPending = gBuffers[0];
static size_t gPendingLen = 0;
static LightEvent gFlushEvent;
static Thread gFlushThread = NULL;
static volatile bool gFlushQuit = false;

// How many times each format string has been logged (by pointer: the formats are string literals).
static struct {
    const char* format;
    uint32_t count;
} gRepeats[N3DS_LOG_REPEAT_SLOTS];

static void N3DSLog_flusher(void* unused);

void N3DSLog_init(void) {
    LightLock_Init(&gLogLock);
    LightLock_Init(&gFileLock);
    gLogReady = true;
    gLogStartMs = osGetTime();
    gLastFlushMs = gLogStartMs;
    // The last run's log survives one relaunch (players restart before they think of copying it).
    remove(N3DS_SD_DIR "log_prev.txt");
    rename(N3DS_SD_DIR "log.txt", N3DS_SD_DIR "log_prev.txt");
    gLogFile = fopen(N3DS_SD_DIR "log.txt", "w");
    LightEvent_Init(&gFlushEvent, RESET_ONESHOT);
    // Core 2 (New 3DS), else the main thread's core, below its priority.
    gFlushThread = threadCreate(N3DSLog_flusher, NULL, 0x4000, 0x3E, 2, false);
    if (gFlushThread == NULL) gFlushThread = threadCreate(N3DSLog_flusher, NULL, 0x4000, 0x3E, -2, false);
}

// Writes the pending lines to the card. gLogLock is held only to swap the buffers, so logging doesn't wait for it.
static void N3DSLog_writeOut(void) {
    LightLock_Lock(&gFileLock);
    LightLock_Lock(&gLogLock);
    char* out = gPending;
    size_t len = gPendingLen;
    gPending = out == gBuffers[0] ? gBuffers[1] : gBuffers[0];
    gPendingLen = 0;
    gLogDirty = false;
    LightLock_Unlock(&gLogLock);
    if (gLogFile != NULL && len > 0) {
        fwrite(out, 1, len, gLogFile);
        fflush(gLogFile);
    }
    LightLock_Unlock(&gFileLock);
}

static void N3DSLog_flusher(void* unused) {
    (void) unused;
    while (!gFlushQuit) {
        LightEvent_Wait(&gFlushEvent);
        N3DSLog_writeOut();
    }
}

void N3DSLog_close(void) {
    if (gFlushThread != NULL) {
        gFlushQuit = true;
        LightEvent_Signal(&gFlushEvent);
        threadJoin(gFlushThread, U64_MAX);
        threadFree(gFlushThread);
        gFlushThread = NULL;
    }
    if (!gLogReady) return;
    N3DSLog_writeOut();
    LightLock_Lock(&gFileLock);
    if (gLogFile != NULL) fclose(gLogFile);
    gLogFile = NULL;
    LightLock_Unlock(&gFileLock);
}

void N3DSLog_tick(void) {
    if (!gLogReady || !gLogDirty) return;
    u64 nowMs = osGetTime();
    if (nowMs - gLastFlushMs < N3DS_LOG_FLUSH_INTERVAL_MS) return;
    gLastFlushMs = nowMs;
    if (gFlushThread != NULL) LightEvent_Signal(&gFlushEvent);
    else N3DSLog_writeOut();
}

// Adds to the pending lines (gLogLock held). A burst that overfills the buffer is cut.
static void N3DSLog_put(const char* text) {
    size_t len = strlen(text);
    if (len > N3DS_LOG_BUFFER - gPendingLen) len = N3DS_LOG_BUFFER - gPendingLen;
    memcpy(gPending + gPendingLen, text, len);
    gPendingLen += len;
    gLogDirty = true;
}

// 0 = log it, 1 = log it with a note that the rest are dropped, 2 = drop it.
static int N3DSLog_repeatState(const char* format) {
    for (int i = 0; i < N3DS_LOG_REPEAT_SLOTS; i++) {
        if (gRepeats[i].format == format) {
            uint32_t n = ++gRepeats[i].count;
            return n < N3DS_LOG_REPEAT_LIMIT ? 0 : n == N3DS_LOG_REPEAT_LIMIT ? 1 : 2;
        }
        if (gRepeats[i].format == NULL) {
            gRepeats[i].format = format;
            gRepeats[i].count = 1;
            return 0;
        }
    }
    return 0;
}

void platformLog(const logType type, const char* format, va_list va) {
    char buffer[1024];
    const char* prefix = "";
    switch (type) {
        case LOG_TYPE_WARNING: prefix = "Warning: "; break;
        case LOG_TYPE_ERROR: prefix = "Error: "; break;
        case LOG_TYPE_DEBUG: prefix = "Debug: "; break;
        default: break;
    }
    if (gLogReady) LightLock_Lock(&gLogLock);
    int repeat = type == LOG_TYPE_WARNING ? N3DSLog_repeatState(format) : 0;
    if (repeat == 2) {
        if (gLogReady) LightLock_Unlock(&gLogLock);
        return;
    }
    int written = snprintf(buffer, sizeof(buffer), "%s", prefix);
    vsnprintf(buffer + written, sizeof(buffer) - (size_t) written, format, va);
    buffer[sizeof(buffer) - 1] = '\0';

    svcOutputDebugString(buffer, (s32) strlen(buffer));
#ifdef N3DS_HWTEST
    hwtLog(buffer);
#endif
    if (gLogFile != NULL) {
        char stamp[96];
        if (gAtLineStart) {
            snprintf(stamp, sizeof(stamp), "[%8.3f] ", (double) (osGetTime() - gLogStartMs) / 1000.0);
            N3DSLog_put(stamp);
        }
        N3DSLog_put(buffer);
        size_t len = strlen(buffer);
        gAtLineStart = len > 0 && buffer[len - 1] == '\n';
        if (repeat == 1) {
            if (!gAtLineStart) N3DSLog_put("\n");
            snprintf(stamp, sizeof(stamp), "[%8.3f] (logged %u times: further copies of this message are dropped)\n",
                (double) (osGetTime() - gLogStartMs) / 1000.0, (unsigned) N3DS_LOG_REPEAT_LIMIT);
            N3DSLog_put(stamp);
            gAtLineStart = true;
        }
    }
    bool now = gLogFile != NULL && (type == LOG_TYPE_ERROR || gPendingLen > N3DS_LOG_BUFFER / 2u);
    if (gLogReady) LightLock_Unlock(&gLogLock);
    // Errors are on the card before going on (a crash may follow); a filling buffer is handed to the thread.
    if (now) {
        if (type == LOG_TYPE_ERROR || gFlushThread == NULL) N3DSLog_writeOut();
        else LightEvent_Signal(&gFlushEvent);
    }
}
