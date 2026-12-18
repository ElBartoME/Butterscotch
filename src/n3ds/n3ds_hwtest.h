#pragma once

// Hardware test hooks (ctr-hwtest: build with -DN3DS_HWLINK=<checkout>). In every other build these are empty.

#include <3ds/types.h>
#include <stdbool.h>

#ifndef RUNNER_DEFINED
#define RUNNER_DEFINED
typedef struct Runner Runner;
#endif

#ifdef N3DS_HWTEST
void N3DSHwtest_boot(void);    // first thing in main()
void N3DSHwtest_start(void);   // after gfxInitDefault()
bool N3DSHwtest_frame(void);   // once per main loop iteration; false: the PC asked the game to leave
// Once per input update: runs the PC's script lines and adds the buttons / touch they hold.
void N3DSHwtest_input(Runner* runner, u32* held, bool* touching, int32_t* touchX, int32_t* touchY);
void N3DSHwtest_shotPoint(void);
void N3DSHwtest_measure(void); // right before the GPU frame ends: GPU command words used by the frame
void N3DSHwtest_frameTimes(double stepMs, double waitMs, double drawMs, double gpuMs, double flushes, double instances);
bool N3DSHwtest_frozen(void); // "freeze 1": draw without stepping the game (comparisons)
bool N3DSHwtest_takeProfileRequest(void); // "profile": log the frame profiler's totals since the last one
void N3DSHwtest_frameDone(void);
void N3DSHwtest_leaving(void);
void N3DSHwtest_exit(void);
#else
static inline void N3DSHwtest_boot(void) {}
static inline void N3DSHwtest_start(void) {}
static inline bool N3DSHwtest_frame(void) { return true; }
static inline void N3DSHwtest_input(MAYBE_UNUSED Runner* runner, MAYBE_UNUSED u32* held, MAYBE_UNUSED bool* touching,
    MAYBE_UNUSED int32_t* touchX, MAYBE_UNUSED int32_t* touchY) {}
static inline void N3DSHwtest_shotPoint(void) {}
static inline void N3DSHwtest_measure(void) {}
static inline void N3DSHwtest_frameTimes(MAYBE_UNUSED double stepMs, MAYBE_UNUSED double waitMs, MAYBE_UNUSED double drawMs,
    MAYBE_UNUSED double gpuMs, MAYBE_UNUSED double flushes, MAYBE_UNUSED double instances) {}
static inline bool N3DSHwtest_frozen(void) { return false; }
static inline bool N3DSHwtest_takeProfileRequest(void) { return false; }
static inline void N3DSHwtest_frameDone(void) {}
static inline void N3DSHwtest_leaving(void) {}
static inline void N3DSHwtest_exit(void) {}
#endif
