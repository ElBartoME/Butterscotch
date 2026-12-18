#include "n3ds_mapbatch.h"

#include <stdlib.h>

typedef struct {
    float row; // the cell's top
    uint32_t order;
    int32_t layer, sprite, frame;
    float x, y;
} N3DSMapSprite;

static struct {
    N3DSMapDraw draw;
    void* user;
    N3DSMapSprite* sprites; // kept between maps
    uint32_t count, capacity;
} gBatch;

// Row, then layer, then sprite (a cell's walls are drawn in sprite order), then frame: frames can be on other pages.
static int N3DSMapBatch_compare(const void* a, const void* b) {
    const N3DSMapSprite* l = (const N3DSMapSprite*) a;
    const N3DSMapSprite* r = (const N3DSMapSprite*) b;
    if (l->row != r->row) return l->row < r->row ? -1 : 1;
    if (l->layer != r->layer) return l->layer < r->layer ? -1 : 1;
    if (l->sprite != r->sprite) return l->sprite < r->sprite ? -1 : 1;
    if (l->frame != r->frame) return l->frame < r->frame ? -1 : 1;
    return l->order < r->order ? -1 : l->order > r->order ? 1 : 0;
}

static void N3DSMapBatch_flush(void) {
    if (gBatch.count > 1) qsort(gBatch.sprites, gBatch.count, sizeof(gBatch.sprites[0]), N3DSMapBatch_compare);
    for (uint32_t i = 0; i < gBatch.count; i++) {
        const N3DSMapSprite* s = &gBatch.sprites[i];
        gBatch.draw(gBatch.user, s->sprite, s->frame, s->x, s->y);
    }
    gBatch.count = 0;
}

void N3DSMapBatch_begin(N3DSMapDraw draw, void* user) {
    gBatch.draw = draw;
    gBatch.user = user;
    gBatch.count = 0;
}

void N3DSMapBatch_add(N3DSMapLayer layer, float cellY, int32_t sprite, int32_t frame, float x, float y) {
    if (gBatch.draw == NULL) return;
    if (gBatch.count == gBatch.capacity) {
        uint32_t capacity = gBatch.capacity == 0 ? 1024 : gBatch.capacity * 2;
        N3DSMapSprite* grown = (N3DSMapSprite*) realloc(gBatch.sprites, capacity * sizeof(*grown));
        if (grown != NULL) {
            gBatch.sprites = grown;
            gBatch.capacity = capacity;
        } else if (gBatch.count > 0) {
            N3DSMapBatch_flush(); // no memory: draw in two goes
        } else {
            gBatch.draw(gBatch.user, sprite, frame, x, y);
            return;
        }
    }
    N3DSMapSprite* s = &gBatch.sprites[gBatch.count];
    s->row = cellY;
    s->order = gBatch.count++;
    s->layer = layer;
    s->sprite = sprite;
    s->frame = frame;
    s->x = x;
    s->y = y;
}

void N3DSMapBatch_end(void) {
    if (gBatch.draw != NULL) N3DSMapBatch_flush();
    gBatch.draw = NULL;
}
