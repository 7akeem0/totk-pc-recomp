// Sharp text above 1080p. The game draws the text of its screens from one sheet of glyph bitmaps that its font engine
// rasterizes for 1920x1080, whatever the output size, so a 4K output shows them stretched. For a larger output the
// renderer shows that sheet from a second one with twice the texels on each side, drawn here from the outlines of the
// fonts the game itself loads: the same glyphs in the same places, so the game's own sheet, metrics, line breaks and
// layout stay as they are. TOTK_SHARP_TEXT=0 turns it off. Game 1.4.3 only.
#pragma once
#include <stdint.h>

#define SHARP_TEXT_SCALE 2

// ---- one glyph (sharp_text_draw.c: no game, no Vulkan)
typedef struct {
    uint32_t code;       // the character
    int size;            // pixels per em
    int ascent;          // from the top of the glyph's place in the sheet to the baseline
    int left, top;       // of the game's bitmap: from the pen to its left edge, from the baseline up to its top
    int w, h;            // the game's bitmap
    int border;          // width of the font's border in pixels, 0 for none (sharp_glyph_draw)
} SharpGlyph;
enum { SHARP_GLYPH_NONE, SHARP_GLYPH_OUTLINE, SHARP_GLYPH_ENLARGED };

// Reads the font at data (OpenType, TrueType, the first font of a collection); NULL when it has no usable outlines.
// data must outlive it.
void *sharp_font_open(const uint8_t *data);
// The glyph's place in the second sheet, in its texels. 0 for a glyph it does not take.
int sharp_glyph_cell(const SharpGlyph *g, int *w, int *h);
// Draws the glyph's place, first row at the top, into out[w * h] of sharp_glyph_cell. game: the game's bitmap, w * h
// bytes. SHARP_GLYPH_OUTLINE: from the font's outline. SHARP_GLYPH_ENLARGED: the font (NULL: unknown) has no outline
// for the character, or one that is not the glyph the game drew, so out is the game's bitmap at twice the size.
// SHARP_GLYPH_NONE: nothing drawn, out of memory.
int sharp_glyph_draw(const void *font, const SharpGlyph *g, const uint8_t *game, uint8_t *out);

// ---- the game's sheet (sharp_text.c)
typedef struct { uint32_t x, y, w, h; } SharpRect;   // texels of the second sheet, rows as they are in memory

void sharp_text_init(void);   // boot.c, after res_init
// Whether this storage is the game's glyph sheet and has a second one.
int sharp_text_is_sheet(uint64_t addr, uint32_t width, uint32_t height);
// The renderer has no memory for the larger image: no further image of the sheet gets one.
void sharp_text_give_up(void);
// What was drawn since *seen, into r[max] (0: nothing). all: r[0] is every row in use, for an image that has none of
// the sheet yet. *seen moves on; the texels are read afterwards with sharp_text_copy.
int sharp_text_changes(uint32_t *seen, int all, SharpRect *r, int max);
uint32_t sharp_text_newest(void);   // *seen of an image that holds everything
void sharp_text_copy(const SharpRect *r, uint8_t *dst);   // r's texels, rows without gaps

// vk_texture.c: an image of the sheet made before sharp_text_is_sheet knew it is made again, with the larger level.
void vk_texture_renew(uint64_t addr);
