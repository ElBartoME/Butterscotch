#pragma once

// AM2R's map cells, grouped by sprite before they are drawn. The map's sprites sit on many atlas pages, so drawing cell
// by cell changes texture on nearly every sprite, and each change is a draw call in the GPU command buffer: opening
// the pause screen with most of the map explored (1682 cells, 3700 texture changes) overflowed it (Codeberg #9).
//
// The map's cells are collected and drawn row by row from the top. A row's cells don't overlap each other, so within a
// row the draws can be sorted by what they are in a cell (their layer), then sprite and frame. Some sprites hang a pixel
// or two into the cell below, which therefore has to come later, as it does in both of the callers' own orders (the
// pause map goes column by column, top to bottom).

#include <stdint.h>

// The order of a cell's parts (draw_mapblock's).
typedef enum {
    N3DS_MAP_BASE,
    N3DS_MAP_CORNER,
    N3DS_MAP_WALL, // walls and passages: within a cell they are drawn in sprite order
    N3DS_MAP_SPECIAL,
    N3DS_MAP_EXPLORED_MARK, // the extra mark of explored states 10 and 11
} N3DSMapLayer;

typedef void (*N3DSMapDraw)(void* user, int32_t sprite, int32_t frame, float x, float y);

// Starts collecting; draw is how a collected sprite is drawn.
void N3DSMapBatch_begin(N3DSMapDraw draw, void* user);
// A cell's sprite. cellY is the cell's top.
void N3DSMapBatch_add(N3DSMapLayer layer, float cellY, int32_t sprite, int32_t frame, float x, float y);
// Draws what is left and stops collecting.
void N3DSMapBatch_end(void);
