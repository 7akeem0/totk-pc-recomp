// tests/sharp_text_check.py: runtime/sharp_text.c and sharp_text_draw.c against a stand-in for the game's glyph cache.
// The stand-in lays its memory out as game 1.4.3 does (the offsets sharp_text.c reads) and draws glyphs of a font the
// runtime ships into a sheet as the game does: rows from the bottom of the memory up, a pixel of margin around each.
#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "host.h"
static int version = 143;
#undef RT_V143
#define RT_V143 (version >= 143)
#define S DRAW_S   // both files are one unit here
#include "sharp_text_draw.c"
#undef S
#include "sharp_text.c"

static unsigned out_h;
static int want = 1, set_on = -1, renewed, originals;
static uint64_t renewed_at;
void rt_log(const char *fmt, ...) { (void)fmt; }
int cfg_bool(const char *name) { return assert(!strcmp(name, "TOTK_SHARP_TEXT")), want; }
void res_wanted(unsigned out[2]) { out[0] = out_h * 16 / 9, out[1] = out_h; }
int rt_patch_set(const char *name) { return assert(!strcmp(name, "sharptext")), 7; }
void rt_patch_switch(int set, int v) { assert(set == 7), set_on = v; }
void vk_texture_renew(uint64_t addr) { renewed++, renewed_at = addr; }
uint64_t rt_original(Cpu *c) { return (void)c, originals++, 0; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }

enum { W = 512, H = 1024, FACE = 3 };
static uint8_t cache[0x2000], sheet[W * H], glyph[0x80], bitmap[0x28 + 256 * 256], big[W * 2 * H * 2];
static char names[0x32 * 8];
static float metrics[7 * 8];
static uint8_t borders[8];
static int32_t bolds[8];
static uint32_t seen;
#define PUT(T, at, v) (*(T *)(at) = (T)(v))
#define ADDR(p) ((uint64_t)(uintptr_t)(p))

static void load(int face, const void *data) {
    Cpu c = {0};
    c.x[1] = ADDR(names + 0x32 * face), c.x[2] = ADDR(data);
    obs_load_font(&c);
}

static void release(uint64_t from) {
    Cpu c = {0};
    c.x[1] = ADDR(bitmap), c.x[2] = ADDR(cache), c.x[3] = ADDR(glyph), c.x[4] = ADDR(sheet), c.x[30] = from;
    obs_release_glyph(&c);
}

static double cover(const uint8_t *ink, int w, int h, int k, int x, int y, int fat) {   // a pixel of k * k samples
    int sum = 0;
    for (int j = y * k; j < (y + 1) * k; j++)
        for (int i = x * k; i < (x + 1) * k; i++) {
            int in = 0;
            for (int b = -fat; b <= fat && !in; b++)
                for (int a = -fat; a <= fat && !in; a++)
                    if (a * a + b * b <= fat * fat && i + a >= 0 && i + a < w && j + b >= 0 && j + b < h) in = ink[(j + b) * w + i + a] > 127;
            sum += in;
        }
    return (double)sum / (k * k);
}

// The game draws code of the font f into its sheet at x, y and hands the bitmap back. The place's height in lines.
static int game_draws(const stbtt_fontinfo *f, int code, int size, int border, int x, int y) {
    enum { K = 6 };
    int ascent = size, x0, y0, x1, y1, w8, h8;
    stbtt_GetCodepointBitmapBox(f, code, stbtt_ScaleForMappingEmToPixels(f, size), stbtt_ScaleForMappingEmToPixels(f, size), &x0, &y0, &x1, &y1);
    x0 -= border, y0 -= border, x1 += border, y1 += border;
    int w = x1 - x0, h = y1 - y0, above = ascent + 1 + y0;   // a pixel below the baseline it reports
    assert(w < 256 && h < 256 && above >= 0);
    w8 = w * K, h8 = h * K;
    uint8_t *ink = calloc((size_t)w8, (size_t)h8);
    float s = stbtt_ScaleForMappingEmToPixels(f, size * K);
    int a0, b0, a1, b1;
    stbtt_GetCodepointBitmapBox(f, code, s, s, &a0, &b0, &a1, &b1);
    stbtt_MakeCodepointBitmap(f, ink + (b0 - y0 * K) * w8 + a0 - x0 * K, a1 - a0, b1 - b0, w8, s, s, code);
    for (int r = 0; r < above + h + 2; r++) memset(sheet + (H - 1 - (y + r)) * W + x, 0, (size_t)w + 2);
    for (int r = 0; r < h; r++)
        for (int i = 0; i < w; i++) {
            double v = cover(ink, w8, h8, K, i, r, 0);
            if (border) v = (v + cover(ink, w8, h8, K, i, r, border * K)) / 2;
            sheet[(H - 1 - (y + above + r)) * W + x + 1 + i] = (uint8_t)(v * 255 + .5);
        }
    free(ink);
    PUT(uint32_t, glyph + 0x30, code), PUT(uint16_t, glyph + 0x34, FACE), PUT(uint16_t, glyph + 0x36, size);
    PUT(uint16_t, glyph + 0x40, x), PUT(uint16_t, glyph + 0x42, y);
    PUT(int16_t, bitmap + 0xc, x0), PUT(int16_t, bitmap + 0xe, -y0 - 1), PUT(int16_t, bitmap + 0x1c, w), PUT(int16_t, bitmap + 0x1e, h);
    borders[FACE] = (uint8_t)border, metrics[7 * FACE + 2] = 1.0f;
    release(GLYPH_DRAWN);
    return above + h;
}

static int take(int all) {   // as the renderer does (vk_texture.c upload_sharp)
    SharpRect r[8];
    int total = 0;
    for (int n; (n = sharp_text_changes(&seen, all, r, 8)); all = 0)
        for (int i = 0; i < n; i++, total++) {
            uint8_t *t = malloc((size_t)r[i].w * r[i].h);
            assert(r[i].x + r[i].w <= W * 2 && r[i].y + r[i].h <= H * 2);
            sharp_text_copy(&r[i], t);
            for (uint32_t y = 0; y < r[i].h; y++) memcpy(big + (r[i].y + y) * W * 2 + r[i].x, t + y * r[i].w, r[i].w);
            free(t);
        }
    return total;
}

// How far the larger sheet, shrunk, is from the game's, and how much finer it is than the game's enlarged, both per ink.
static void compare(double *off, double *finer) {
    double ink = 0, d = 0, e = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int g = sheet[y * W + x], s = 0;
            for (int j = 0; j < 4; j++) {
                int v = big[(y * 2 + j / 2) * W * 2 + x * 2 + j % 2];
                s += v, e += abs(v - g) / 4.0;
            }
            ink += g, d += fabs(s / 4.0 - g);
        }
    *off = d / ink, *finer = e / ink;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *fp = fopen(argv[1], "rb");
    assert(fp);
    static uint8_t font[1 << 20];
    assert(fread(font, 1, sizeof font, fp) > 1000);
    fclose(fp);
    stbtt_fontinfo f;
    assert(stbtt_InitFont(&f, font, 0));
    PUT(uint64_t, cache + 0x18, ADDR(names)), PUT(uint32_t, cache + 0x28, W), PUT(uint32_t, cache + 0x2c, H);
    PUT(uint64_t, cache + 0x1bf0, ADDR(metrics)), PUT(uint64_t, cache + 0x1bf8, ADDR(bolds)), PUT(uint64_t, cache + 0x1c00, ADDR(borders));

    // Off: the setting, an output the game's text fits, another version of the game.
    static const struct { int want, version; unsigned h; int on; } cases[] = {
        {0, 143, 2160, 0}, {1, 143, 1080, 0}, {1, 143, 720, 0}, {1, 121, 2160, 0}, {1, 143, 1440, 1}, {1, 143, 2160, 1}};
    for (int i = 0; i < 6; i++) {
        want = cases[i].want, version = cases[i].version, out_h = cases[i].h;
        sharp_text_init();
        assert(on == cases[i].on && set_on == cases[i].on);
        if (!on) load(FACE, font), game_draws(&f, 'A', 45, 0, 0, 0), assert(!newest && !pixels && !nfaces);
    }

    double off, finer;
    static const uint8_t junk[64] = "not a font";
    load(FACE + 1, junk), load(FACE, font), load(FACE, font);
    assert(nfaces == 2 && !sharp_text_is_sheet(ADDR(sheet), W, H));
    release(GLYPH_DRAWN - 4);   // another caller of the engine's function
    assert(!newest);

    int x = 0, y = 0, n = 0;
    for (const char *p = "AgjWQ8@%"; *p; p++, x += 60, n++) game_draws(&f, *p, 45, 0, x, y);
    x = 0, y = 70;
    for (const char *p = "AgjWQ8@%"; *p; p++, x += 50, n++) game_draws(&f, *p, 30, 2, x, y);
    assert(newest == (uint32_t)n && renewed == 1 && renewed_at == ADDR(sheet));
    assert(sharp_text_is_sheet(ADDR(sheet), W, H) && !sharp_text_is_sheet(ADDR(sheet), H, W) && !sharp_text_is_sheet(ADDR(sheet) + 16, W, H));
    assert(take(1) == 1 && !take(0));
    compare(&off, &finer);
    printf("drawn from the outlines: %.3f off the game's when shrunk, %.3f finer than the game's enlarged\n", off, finer);
    assert(off < .06 && finer > .09);

    // A place the game uses again holds the new glyph alone; only what changed is handed on.
    for (int i = 0; i < 3; i++) game_draws(&f, "@il"[i], 45, 0, 0, 0);
    assert(take(0) == 3);
    double again;
    compare(&again, &finer);
    assert(again < .06);

    // What has no outline here, or a bold weight, keeps the game's picture.
    memset(sheet, 0, sizeof sheet), memset(big, 0, sizeof big), memset(pixels, 0, (size_t)W * 2 * H * 2);
    bolds[FACE] = 1000;
    game_draws(&f, 'W', 45, 0, 100, 300);
    bolds[FACE] = 0;
    faces[1].name++;
    game_draws(&f, 'Q', 45, 0, 200, 300);
    faces[1].name--;
    assert(take(0) == 2);
    compare(&off, &finer);
    printf("the game's bitmap enlarged: %.3f off when shrunk\n", off);
    assert(off < .25 && finer < .25);

    // More glyphs than are remembered, over the whole sheet: everything in use at once.
    for (int i = 0; i < 300; i++) game_draws(&f, 'a' + i % 26, 30, 0, i % 12 * 40, i / 12 * 40);
    assert(take(0) == 1 && !take(0));
    memset(sheet, 0, sizeof sheet), memset(pixels, 0, (size_t)W * 2 * H * 2);
    game_draws(&f, 'g', 45, 0, W - 40, H - 60);   // the sheet's last line
    memset(big, 0, sizeof big);
    assert(take(0) == 1);
    compare(&off, &finer);
    assert(off < .06);

    sharp_text_give_up();
    assert(!sharp_text_is_sheet(ADDR(sheet), W, H));
    puts("ok");
    return 0;
}
