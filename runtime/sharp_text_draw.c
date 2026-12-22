// One glyph of the second sheet: see sharp_text.h.
#include "sharp_text.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "third_party/imgui/imstb_truetype.h"
#pragma GCC diagnostic pop

enum { S = SHARP_TEXT_SCALE, MAX_SIDE = 1024 };

void *sharp_font_open(const uint8_t *data) {
    stbtt_fontinfo *f = calloc(1, sizeof *f);
    int start = stbtt_GetFontOffsetForIndex(data, 0);
    if (f && start >= 0 && stbtt_InitFont(f, data, start)) return f;
    free(f);
    return NULL;
}

// A glyph's place in the sheet is its own from the line's top to two rows below the bitmap, with an empty column on
// each side. The game's quads reach half a pixel beyond the bitmap.
int sharp_glyph_cell(const SharpGlyph *g, int *w, int *h) {
    int above = g->ascent - g->top;
    if (g->w < 1 || g->h < 1 || g->w > MAX_SIDE || g->h > MAX_SIDE || above < -MAX_SIDE || above > MAX_SIDE ||
        above + g->h < 1)
        return 0;
    *w = (g->w + 2) * S, *h = (above + g->h + 2) * S;
    return 1;
}

static int game_at(const SharpGlyph *g, const uint8_t *px, int x, int y) {
    return x < 0 || y < 0 || x >= g->w || y >= g->h ? 0 : px[(size_t)y * (size_t)g->w + (size_t)x];
}

// The game's bitmap at twice the size, as linear filtering shows it (one more texel on each side).
static uint8_t enlarged(const SharpGlyph *g, const uint8_t *px, int x, int y) {
    int fx = x >> 1, fy = y >> 1, nx = x & 1 ? fx + 1 : fx - 1, ny = y & 1 ? fy + 1 : fy - 1;
    return (uint8_t)((9 * game_at(g, px, fx, fy) + 3 * game_at(g, px, nx, fy) + 3 * game_at(g, px, fx, ny) +
                      game_at(g, px, nx, ny) + 8) >> 4);
}
_Static_assert(SHARP_TEXT_SCALE == 2, "enlarged() is for twice the size");

// ---- the border
// A font with a border b is stored in two ranges, which its layouts colour apart: the glyph at the full value and a band
// b pixels wide around it at half (the game's glyph update, main+0xcd8d78, takes the glyph drawn b pixels fatter and
// subtracts half of what the outline alone covers there).
typedef struct { float *d; int w, h; float reach; } Field;   // distance to the outline, up to reach

static void near_segment(const Field *f, float ax, float ay, float bx, float by) {
    int x0 = (int)floorf(fminf(ax, bx) - f->reach), x1 = (int)ceilf(fmaxf(ax, bx) + f->reach);
    int y0 = (int)floorf(fminf(ay, by) - f->reach), y1 = (int)ceilf(fmaxf(ay, by) + f->reach);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > f->w) x1 = f->w;
    if (y1 > f->h) y1 = f->h;
    float ux = bx - ax, uy = by - ay, len = ux * ux + uy * uy, inv = len > 0 ? 1 / len : 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f - ax, py = (float)y + 0.5f - ay, t = (px * ux + py * uy) * inv;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float dx = px - t * ux, dy = py - t * uy, d = dx * dx + dy * dy;
            float *o = &f->d[(size_t)y * (size_t)f->w + (size_t)x];
            if (d < *o) *o = d;
        }
}

// The outline as line segments: a curve in steps of about a texel and a half.
static void distances(const Field *f, const stbtt_vertex *v, int n, float sx, float sy, float ox, float oy) {
    float px = 0, py = 0;
    for (int i = 0; i < n; i++) {
        float x = ox + sx * v[i].x, y = oy - sy * v[i].y;
        if (v[i].type == STBTT_vline) {
            near_segment(f, px, py, x, y);
        } else if (v[i].type != STBTT_vmove) {
            float cx = ox + sx * v[i].cx, cy = oy - sy * v[i].cy, dx = cx, dy = cy;
            if (v[i].type == STBTT_vcubic) dx = ox + sx * v[i].cx1, dy = oy - sy * v[i].cy1;
            float len = hypotf(cx - px, cy - py) + hypotf(dx - cx, dy - cy) + hypotf(x - dx, y - dy);
            int steps = 2 + (int)fminf(len / 1.5f, 62);
            float lx = px, ly = py;
            for (int k = 1; k <= steps; k++) {
                float t = (float)k / (float)steps, u = 1 - t, qx, qy;
                if (v[i].type == STBTT_vcubic) {
                    qx = u * u * u * px + 3 * u * u * t * cx + 3 * u * t * t * dx + t * t * t * x;
                    qy = u * u * u * py + 3 * u * u * t * cy + 3 * u * t * t * dy + t * t * t * y;
                } else {
                    qx = u * u * px + 2 * u * t * cx + t * t * x;
                    qy = u * u * py + 2 * u * t * cy + t * t * y;
                }
                near_segment(f, lx, ly, qx, qy);
                lx = qx, ly = qy;
            }
        }
        px = x, py = y;
    }
}

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static int draw_border(const stbtt_fontinfo *font, int index, float scale, int pen, int base, int border, uint8_t *out,
                       int w, int h) {
    float width = (float)(border * S);
    Field f = {malloc((size_t)w * (size_t)h * sizeof(float)), w, h, width + 1};
    if (!f.d) return 0;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) f.d[i] = 1e6f;
    stbtt_vertex *v;
    int n = stbtt_GetGlyphShape(font, index, &v);
    distances(&f, v, n, scale, scale, (float)pen, (float)base);
    stbtt_FreeShape(font, v);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        float ink = (float)out[i] / 255, fat = fmaxf(ink, clamp01(width + 0.5f - sqrtf(f.d[i])));
        out[i] = (uint8_t)((fat + ink) * 127.5f + 0.5f);
    }
    free(f.d);
    return 1;
}

// The outline, drawn into the place with the pen and the baseline where the game's bitmap has them: the game's engine
// draws every glyph a pixel below the baseline it reports. It also moves edges by up to a pixel, so the outline can
// reach a little further than the bitmap; what lies outside the place is cut, as the game cuts a glyph higher than the
// line at the line's top.
static int draw_outline(uint8_t *out, int w, int h, const stbtt_fontinfo *font, int index, const SharpGlyph *g) {
    float scale = stbtt_ScaleForMappingEmToPixels(font, (float)(g->size * S));
    int pen = (1 - g->left) * S, base = (g->ascent + 1) * S, x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(font, index, scale, scale, &x0, &y0, &x1, &y1);
    x0 += pen, x1 += pen, y0 += base, y1 += base;
    int bw = x1 - x0, bh = y1 - y0, over = (g->ascent - g->top) * S;
    if (bw < 1 || bh < 1 || x0 < 0 || x1 > w || y0 < (over < 0 ? over : 0) - S || y1 > h)
        return 0;
    uint8_t *ink = calloc((size_t)bw * (size_t)bh, 1);
    if (!ink) return 0;
    stbtt_MakeGlyphBitmap(font, ink, bw, bh, bw, scale, scale, index);
    for (int y = y0 < 0 ? 0 : y0; y < y1; y++)
        memcpy(out + (size_t)y * (size_t)w + x0, ink + (size_t)(y - y0) * (size_t)bw, (size_t)bw);
    free(ink);
    return !g->border || draw_border(font, index, scale, pen, base, g->border, out, w, h);
}

// Whether the drawing is the game's bitmap, only finer. The game's engine places edges up to a pixel off the outline,
// so ink counts as different only where the other one has none like it within a pixel, up to a sixteenth of all.
static int out_at(const uint8_t *out, int w, int h, int x, int y) {
    if (x < 0 || y < 0 || x >= w / S || y >= h / S) return 0;
    int sum = 0;
    for (int j = 0; j < S; j++)
        for (int i = 0; i < S; i++) sum += out[(size_t)(y * S + j) * (size_t)w + (size_t)(x * S + i)];
    return sum / (S * S);
}
static int same_glyph(const SharpGlyph *g, const uint8_t *game, const uint8_t *out, int w, int h) {
    int64_t ink = 0, off = 0;
    int above = g->ascent - g->top;
    for (int y = 0; y < h / S; y++)
        for (int x = 0; x < w / S; x++) {
            int low = game_at(g, game, x - 1, y - above), fine = out_at(out, w, h, x, y), a = 0, b = 0;
            if (!low && !fine) continue;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int l = game_at(g, game, x - 1 + i, y - above + j), f = out_at(out, w, h, x + i, y + j);
                    if (l > a) a = l;
                    if (f > b) b = f;
                }
            ink += low;
            off += (low > b ? low - b : 0) + (fine > a ? fine - a : 0);
        }
    return off * 16 <= ink;
}

int sharp_glyph_draw(const void *font, const SharpGlyph *g, const uint8_t *game, uint8_t *out) {
    int w, h, above = g->ascent - g->top;
    if (!sharp_glyph_cell(g, &w, &h)) return SHARP_GLYPH_NONE;
    memset(out, 0, (size_t)w * (size_t)h);
    int index = font ? stbtt_FindGlyphIndex(font, (int)g->code) : 0;
    if (index && draw_outline(out, w, h, font, index, g) && same_glyph(g, game, out, w, h)) return SHARP_GLYPH_OUTLINE;
    memset(out, 0, (size_t)w * (size_t)h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) out[(size_t)y * (size_t)w + (size_t)x] = enlarged(g, game, x - S, y - above * S);
    return SHARP_GLYPH_ENLARGED;
}
