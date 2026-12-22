// The second glyph sheet of sharp_text.h: which fonts the game loaded, what it draws into its sheet, and the texels the
// renderer (vk_texture.c) copies into the larger image.
//
// The game draws its glyphs on a thread of its own (main+0xcd8810, nn::font's texture cache). For each it asks the font
// engine for a bitmap, copies it into the sheet and gives it back with ScalableFontEngine::ReleasesGlyph. The set
// sharptext (recomp/patches-v143.txt) hands that last call the cache, the glyph and the sheet as well, and the
// observer below draws the glyph a second time from the font's outline, on that same thread. The game marks the glyph
// as ready after it, so no draw uses a glyph whose texels are not there yet. Neither the engine nor its work memory
// is asked for anything more than the game asks for itself.
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "sharp_text.h"

enum { S = SHARP_TEXT_SCALE, FACES = 256, RING = 256 };
#define GLYPH_DRAWN (MOD_MAIN_BASE + 0xcd8ff4)   // the return address of the call the set sharptext patches

static int on;                      // set before the game starts
static volatile int32_t gave_up;

// The fonts by the name the game gives its engine: the engine's name buffer of each face (cache +0x18, 0x32 bytes each).
// Loaded and used on the threads of the game that draw glyphs, under the lock.
static PlatMutex lock = PLAT_MUTEX_INIT;
static struct { uint64_t name, data; void *font; } faces[FACES];
static int nfaces;

// The second sheet: sheet_w * S by sheet_h * S texels, rows as in the game's (the last row is the top of the first
// line). Zero pages until a glyph is drawn there, so it takes the memory of the lines in use.
static uint8_t *pixels;
static uint32_t sheet_w, sheet_h, first_row;   // first_row: the lowest row in use
static uint64_t sheet_addr;                    // 0 until the first glyph; written last
static SharpRect ring[RING];                   // what drawing number n (from 1) wrote: ring[n % RING]
static uint32_t newest;

void sharp_text_init(void) {
    unsigned out[2];
    res_wanted(out);
    int set = rt_patch_set("sharptext"), want = cfg_bool("TOTK_SHARP_TEXT");
    on = RT_V143 && set >= 0 && want && out[1] > 1080;
    if (set >= 0) rt_patch_switch(set, on);
    rt_log("sharp text: %s", on                     ? "on"
                             : !want                ? "off (TOTK_SHARP_TEXT)"
                             : set < 0 || !RT_V143 ? "off: game 1.4.3 only"
                                                    : "off: the game's own text fits this output size");
}

int sharp_text_is_sheet(uint64_t addr, uint32_t width, uint32_t height) {
    uint64_t a = __atomic_load_n(&sheet_addr, __ATOMIC_ACQUIRE);
    return a && a == addr && width == sheet_w && height == sheet_h && !__atomic_load_n(&gave_up, __ATOMIC_RELAXED);
}

void sharp_text_give_up(void) {
    if (!__atomic_exchange_n(&gave_up, 1, __ATOMIC_RELAXED))
        rt_log("sharp text: no memory for the larger glyph sheet; the game's own is shown");
}

uint32_t sharp_text_newest(void) { return __atomic_load_n(&newest, __ATOMIC_ACQUIRE); }

int sharp_text_changes(uint32_t *seen, int all, SharpRect *r, int max) {
    plat_mutex_lock(&lock);
    int n = 0;
    uint32_t behind = newest - *seen;
    if (all || behind > RING) {
        r[n++] = (SharpRect){0, first_row, sheet_w * S, sheet_h * S - first_row};
        *seen = newest;
    } else {
        while (n < max && *seen != newest) r[n++] = ring[++*seen % RING];
    }
    plat_mutex_unlock(&lock);
    return n;
}

void sharp_text_copy(const SharpRect *r, uint8_t *dst) {
    plat_mutex_lock(&lock);
    for (uint32_t y = 0; y < r->h; y++)
        memcpy(dst + (size_t)y * r->w, pixels + (size_t)(r->y + y) * sheet_w * S + r->x, r->w);
    plat_mutex_unlock(&lock);
}

// The game loads every face it uses under a name buffer of its own, once per font engine: the same name and data.
static void obs_load_font(Cpu *c) {
    uint64_t name = c->x[1], data = c->x[2];
    rt_original(c);
    if (!on || !data) return;
    plat_mutex_lock(&lock);
    int i = 0;
    while (i < nfaces && faces[i].name != name) i++;
    if (i < FACES && (i == nfaces || faces[i].data != data)) {
        free(faces[i].font);
        faces[i].name = name, faces[i].data = data;
        faces[i].font = sharp_font_open((const uint8_t *)(uintptr_t)data);
        if (i == nfaces) nfaces++;
        if (!faces[i].font) rt_log("sharp text: font %d has no outlines this can read; its text stays as it is", i);
    }
    plat_mutex_unlock(&lock);
}

// The game's bitmap of the glyph, from its sheet.
static void read_game(const SharpGlyph *g, uint32_t x, uint32_t y, const uint8_t *sheet, uint32_t w, uint32_t h,
                      uint8_t *out) {
    for (int r = 0; r < g->h; r++) {
        int64_t row = (int64_t)h - 1 - ((int64_t)y + g->ascent - g->top + r);
        if (row < 0 || row >= h) memset(out + (size_t)r * (size_t)g->w, 0, (size_t)g->w);
        else memcpy(out + (size_t)r * (size_t)g->w, sheet + (size_t)row * w + x + 1, (size_t)g->w);
    }
}

static void glyph_drawn(uint64_t cache, uint64_t glyph, uint64_t sheet, uint64_t bitmap) {
    uint32_t w = LD32(cache + 0x28), h = LD32(cache + 0x2c), face = LD16(glyph + 0x34);
    if (!w || !h || w > 4096 || h > 4096) return;
    uint32_t x = LD16(glyph + 0x40), y = LD16(glyph + 0x42);
    SharpGlyph g = {.code = LD32(glyph + 0x30), .size = LD16(glyph + 0x36), .left = (int16_t)LD16(bitmap + 0xc),
                    .top = (int16_t)LD16(bitmap + 0xe), .w = (int16_t)LD16(bitmap + 0x1c),
                    .h = (int16_t)LD16(bitmap + 0x1e)};
    float ascent;   // of the face, per pixel of size (main+0xcd8934)
    memcpy(&ascent, (const void *)(uintptr_t)(LD64(cache + 0x1bf0) + 0x1c * (uint64_t)face + 8), 4);
    g.ascent = (int)(ascent * (float)g.size + 0.5f);
    g.border = LD8(LD64(cache + 0x1c00) + face);
    int bold = LD32(LD64(cache + 0x1bf8) + 4 * (uint64_t)face) != 0;   // drawn fatter than its outline
    int cw, ch;
    if (!sharp_glyph_cell(&g, &cw, &ch) || x + (uint32_t)g.w + 2 > w || y >= h) return;

    int fresh = 0;
    plat_mutex_lock(&lock);
    if (!pixels && (pixels = calloc((size_t)w * S, (size_t)h * S))) {
        sheet_w = w, sheet_h = h, first_row = h * S;
        fresh = 1;
    }
    const void *font = NULL;
    uint64_t name = LD64(cache + 0x18) + 0x32 * (uint64_t)face;
    for (int i = 0; i < nfaces && !bold; i++)
        if (faces[i].name == name) font = faces[i].font;
    plat_mutex_unlock(&lock);
    if (!pixels) return sharp_text_give_up();
    if (!fresh && (sheet != sheet_addr || w != sheet_w || h != sheet_h)) {   // seen in no build: the game keeps one
        static int logged;
        if (!logged++) rt_log("sharp text: a second glyph sheet at %#llx stays as it is", (unsigned long long)sheet);
        return;
    }

    uint8_t *game = malloc((size_t)g.w * (size_t)g.h), *out = malloc((size_t)cw * (size_t)ch);
    int how = SHARP_GLYPH_NONE;
    if (game && out) {
        read_game(&g, x, y, (const uint8_t *)(uintptr_t)sheet, w, h, game);
        how = sharp_glyph_draw(font, &g, game, out);
        static int nlog;   // (one thread draws the glyphs)
        if (how == SHARP_GLYPH_ENLARGED && nlog < 20)
            nlog++, rt_log("sharp text: U+%04X of face %u at %d px: the game's bitmap enlarged", g.code, face, g.size);
    }
    if (how != SHARP_GLYPH_NONE) {
        int64_t top = ((int64_t)h - y) * S - 1;   // the row of the glyph's first line; the next ones go down in memory
        int rows = top + 1 < ch ? (int)top + 1 : ch;
        plat_mutex_lock(&lock);
        for (int r = 0; r < rows; r++)
            memcpy(pixels + (size_t)(top - r) * w * S + x * S, out + (size_t)r * (size_t)cw, (size_t)cw);
        SharpRect at = {x * S, (uint32_t)(top + 1 - rows), (uint32_t)cw, (uint32_t)rows};
        if (at.y < first_row) first_row = at.y;
        ring[(newest + 1) % RING] = at;
        __atomic_store_n(&newest, newest + 1, __ATOMIC_RELEASE);
        plat_mutex_unlock(&lock);
    }
    free(game);
    free(out);
    if (fresh) {
        rt_log("sharp text: the game's %ux%u glyph sheet at %#llx gets a %ux%u one", w, h, (unsigned long long)sheet,
               w * S, h * S);
        __atomic_store_n(&sheet_addr, sheet, __ATOMIC_RELEASE);
        vk_texture_renew(sheet);   // an image made before the sheet was known has the game's size
    }
}

// The set sharptext adds x2 to x4 to the arguments of the glyph update's own call.
static void obs_release_glyph(Cpu *c) {
    if (on && c->x[30] == GLYPH_DRAWN) glyph_drawn(c->x[2], c->x[3], c->x[4], c->x[1]);
    rt_original(c);
}

HOST_OBSERVER("_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj", obs_load_font);
HOST_OBSERVER("_ZN2nn6fontll18ScalableFontEngine13ReleasesGlyphEPv", obs_release_glyph);
