#include <aribcaption/aribcaption.h>
int main(void) {
    aribcc_bitmap_t b = {0};
    b.x = 1; b.y = 2; b.width = 1; b.height = 1;
    aribcc_paint_item_t p;
    p.kind = ARIBCC_PAINT_BITMAP; p.index = 0;
    aribcc_caption_t c = {0};
    c.bitmaps = &b; c.bitmap_count = 1; c.paint_order = &p; c.paint_count = 1;
    if (c.bitmaps[0].x != 1 || p.kind != ARIBCC_PAINT_BITMAP) return 1;
    // A fully zeroed caption cleans up repeatedly without touching caller memory.
    aribcc_caption_t empty = {0};
    aribcc_caption_cleanup(&empty);
    aribcc_caption_cleanup(&empty);
    return 0;
}
