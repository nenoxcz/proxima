// lock.c - the lock screen's picture and clock (stage 70). The clock is
// like the Lock Screen clock of iOS 26 and 27: very big, stretched tall, in
// Liquid Glass that bends the wallpaper behind it, and with the photo's
// subject in front of it (the depth effect) when the picture has a clear sky
// above the subject. The pointer moves the picture and the clock by different
// amounts (a small parallax: the clock floats over the photo).
//
// The subject is found without a model: per column, the first run of rows
// from the top that is not sky (bright, and blue or pale like a cloud).
// A picture where that does not hold for most columns gets no depth effect.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "desk.h"
#include "lock.h"

static uint8_t* dmask;         // the subject: 255 in front of the clock
static int dtop;               // first row with any subject
int lock_has_depth;

// sky: bright, and blue or pale (a cloud, even one lit pink at sunset)
static inline int is_sky(uint32_t p) {
    int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int L = (54 * r + 183 * g + 18 * b) >> 8;
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    return (L > 133 && b >= r - 12 && b >= g - 8) ||
           (L > 83 && b >= r + 14 && b >= g && g >= r + 6) ||
           // Dusky violet clouds over the ridge. Texture is checked in sky_at.
           (L > 105 && mn > 95 && mx - mn < 26 && b > r - 17 && b >= g) ||
           (L > 148 && mn > 127 && mx - mn < 59);
}

// A limestone ridge and a sunlit cloud can be equally bright. Rock has
// much more fine detail. Check that detail before accepting a sky pixel.
static inline int sky_at(const uint32_t* p, int x, int y, int width, int stride) {
    if (!is_sky(*p)) return 0;
    if (!x || !y || x+1 == width) return 1;
    int g = (int)(*p >> 8) & 255;
    int dx = abs(g - (int)((p[1] >> 8) & 255)) + abs(g - (int)((p[-1] >> 8) & 255));
    int dy = abs(g - (int)((p[-stride] >> 8) & 255));
    return dx+dy < 32;
}

// A portrait can have much more sky above the subject than fits on screen.
// Find the skyline on the source before scaling it or applying the scrim.
// Return a normalized crop so the picker uses the same framing as the screen.
float lock_crop(plutovg_surface_t* pic) {
    int w = plutovg_surface_get_width(pic), h = plutovg_surface_get_height(pic);
    float visible = (float)w * SH / SW;
    if (h <= visible + 1 || w < 96 || h < 96) return .5f;
    const uint32_t* pixels = (const uint32_t*)plutovg_surface_get_data(pic);
    int stride = plutovg_surface_get_stride(pic) / 4;
    int center[32], count = 0, found = 0;
    int step = h / 720 + 1;
    for (int j = 0; j < 96; j++) {
        int x = (2*j+1)*w/192;
        int run = 0, sky = 0, rows = 0;
        for (int y = 0; y < h; y += step) {
            if (sky_at(pixels+(size_t)y*stride+x,x,y,w,stride)) { run = 0; sky++; }
            else run++;
            rows++;
            if (run < 8) continue;
            int edge = y - 7*step;
            if (edge >= h/8 && edge < h*9/10 && sky*100 >= (rows-run)*85) {
                found++;
                if (j >= 32 && j < 64) {
                    int i = count++;
                    while (i > 0 && center[i-1] > edge) { center[i] = center[i-1]; i--; }
                    center[i] = edge;
                }
            }
            break;
        }
    }
    if (found < 68 || count < 24) return .5f;
    // A few spurious columns must not move the whole picture. Place the
    // highest broad peak just inside the bottom of the large clock.
    float top = center[2] - visible * .316f;
    // Avoid a fractional resampling shift if the subject is already aligned.
    if (fabsf(top - (h-visible)*.5f) <= visible*.022f) return .5f;
    return top <= 0 ? 0 : top >= h-visible ? 1 : top / (h-visible);
}

void lock_wall_build(void) {
    free(dmask); dmask = NULL;
    lock_has_depth = 0;
    const uint32_t* w = (const uint32_t*)plutovg_surface_get_data(wall_scene);
    int y0 = SH * 12 / 100, y1 = SH * 78 / 100, found = 0, skyish = 0, rows = 0;
    int* bound = malloc(sizeof(int) * SW);
    for (int x = 0; x < SW; x++) {
        bound[x] = -1;
        unsigned history = 0;
        for (int y = y0; y < y1; y++) {
            history = ((history << 1) | !sky_at(w+(size_t)y*SW+x,x,y,SW,SW)) & 255;
            if (__builtin_popcount(history) >= 6) {
                bound[x] = y - (31 - __builtin_clz(history));
                break;
            }
        }
        if (bound[x] >= 0) {
            found++;
            for (int y = 0; y < bound[x]; y += 4, rows++) skyish += is_sky(w[(size_t)y * SW + x]);
        }
    }
    // most columns need a sky over a subject, and the sky must be sky
    if (found < SW * 7 / 10 || skyish < rows * 85 / 100) { free(bound); return; }
    // one column that took a bright rock for sky would leave a slit: the
    // median of the 9 columns around each
    int* mb = malloc(sizeof(int) * SW);
    for (int x = 0; x < SW; x++) {
        int v[9], k = 0;
        for (int d = -4; d <= 4; d++) { int xx = x + d < 0 ? 0 : x + d >= SW ? SW - 1 : x + d; v[k++] = bound[xx] >= 0 ? bound[xx] : SH; }
        for (int i = 1; i < 9; i++) for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
        mb[x] = v[4];
    }
    dmask = calloc((size_t)SW * SH, 1);
    dtop = SH;
    for (int x = 0; x < SW; x++) {
        int b = mb[x];
        if (b < dtop) dtop = b;
        for (int y = b; y < SH; y++) dmask[(size_t)y * SW + x] = 255;
    }
    free(mb);
    // soften the edge: a 3 x 3 average
    uint8_t* t = malloc((size_t)SW * SH);
    memcpy(t, dmask, (size_t)SW * SH);
    for (int y = dtop > 0 ? dtop - 1 : 0; y < SH - 1; y++)
        for (int x = 1; x < SW - 1; x++) {
            int s = 0;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) s += t[(size_t)(y + dy < 0 ? 0 : y + dy) * SW + x + dx];
            dmask[(size_t)y * SW + x] = (uint8_t)(s / 9);
        }
    free(t);
    free(bound);
    if (dtop > 0) dtop--;
    lock_has_depth = 1;
}

// --- The glass clock --------------------------------------------------------------
static void fblur(float* m, int w, int h, int r) {
    float* t = malloc(sizeof(float) * (size_t)(w > h ? w : h));
    float k = 1.0f / (2 * r + 1);
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {
            float* row = m + (size_t)y * w, s = 0;
            for (int i = -r; i <= r; i++) s += row[i < 0 ? 0 : i >= w ? w - 1 : i];
            for (int x = 0; x < w; x++) {
                t[x] = s * k;
                int a = x - r, b = x + r + 1;
                s += row[b >= w ? w - 1 : b] - row[a < 0 ? 0 : a];
            }
            memcpy(row, t, sizeof(float) * (size_t)w);
        }
        for (int x = 0; x < w; x++) {
            float s = 0;
            for (int i = -r; i <= r; i++) s += m[(size_t)(i < 0 ? 0 : i >= h ? h - 1 : i) * w + x];
            for (int y = 0; y < h; y++) {
                t[y] = s * k;
                int a = y - r, b = y + r + 1;
                s += m[(size_t)(b >= h ? h - 1 : b) * w + x] - m[(size_t)(a < 0 ? 0 : a) * w + x];
            }
            for (int y = 0; y < h; y++) m[(size_t)y * w + x] = t[y];
        }
    }
    free(t);
}

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

// --- the clock's faces (stage 71): the user picks one in Settings ---------------------------
// Each is drawn at its own size so the digits come out about as tall; track is
// the letter spacing (em), lift how far the glass is lifted toward white (at
// the top, at the bottom: the thin serifs need a milky glass to be seen), date
// the date's size in the same face (0: the date stays in Inter).
extern const unsigned char font_disp[], font_clock[];
extern const unsigned char face_interdisplay_medium[], face_interdisplay_light[], face_interdisplay_black[],
    face_robotoflex_tallbold[], face_robotoflex_narrow[], face_robotoflex_talllight[], face_oswald_semibold[],
    face_outfit_semibold[], face_proximadidone_bold[], face_instrumentserif_regular[], face_gloock_regular[],
    face_bigshoulders_bold[], face_unbounded_medium[], face_syne_bold[];
const lock_face_t LOCK_FACES[] = {
    { "Inter Display",        font_disp,                    275, 0,      .36f, .24f, 0 },
    { "Roboto Flex",          face_robotoflex_tallbold,     263, 0,      .36f, .24f, 0 },
    { "Roboto Flex Narrow",   face_robotoflex_narrow,       263, 0,      .36f, .24f, 0 },
    { "Roboto Flex Light",    face_robotoflex_talllight,    263, 0,      .36f, .24f, 0 },
    { "Oswald",               face_oswald_semibold,         247, 0,      .36f, .24f, 0 },
    { "Outfit",               face_outfit_semibold,         285, 0,      .36f, .24f, 0 },
    { "Inter Display Medium", face_interdisplay_medium,     248, -0.01f, .36f, .24f, 0 },
    { "Inter Display Bold",   font_clock,                   248, -0.035f, .36f, .24f, 0 },
    { "Inter Display Light",  face_interdisplay_light,      260, -0.01f, .36f, .24f, 0 },
    { "Inter Display Black",  face_interdisplay_black,      240, -0.04f, .36f, .24f, 0 },
    { "Didone",               face_proximadidone_bold,      250, 0,      .80f, .70f, 24 },
    { "Instrument Serif",     face_instrumentserif_regular, 260, 0,      .80f, .70f, 27 },
    { "Gloock",               face_gloock_regular,          234, 0,      .36f, .24f, 23 },
    { "Big Shoulders",        face_bigshoulders_bold,       230, 0.01f,  .36f, .24f, 0 },
    { "Unbounded",            face_unbounded_medium,        220, -0.02f, .36f, .24f, 0 },
    { "Syne",                 face_syne_bold,               270, 0,      .36f, .24f, 22 },
};
const int LOCK_NFACES = (int)(sizeof LOCK_FACES / sizeof LOCK_FACES[0]);
static int face_now = -1;
const lock_face_t* lock_face(void) {
    int i = P.lockface >= 0 && P.lockface < LOCK_NFACES ? P.lockface : 0;
    if (i != face_now) { text_clock_face(LOCK_FACES[i].ttf); face_now = i; }
    return &LOCK_FACES[i];
}

lock_clock_t lock_clock_make(const char* s, float size, float sy, float cx, float top) {
    lock_clock_t c = { 0 };
    const lock_face_t* fc = lock_face();
    text_mask_track = fc->track;   // for the two calls below only
    const int pad = 40;
    float tw = text_mask_w(F_CLOCK, size, s);
    int w = (int)tw + 2 * pad, h = (int)(size * sy * 1.5f) + 2 * pad;
    uint8_t* a8 = calloc((size_t)w * h, 1);
    // the baseline a little over one em down: digits of any face fit above it
    float base = pad + size * sy * 1.15f;
    text_mask(F_CLOCK, size, sy, s, a8, w, h, pad, base - font_asc(F_CLOCK) * size * sy);
    text_mask_track = 0;
    // trim the rows that hold nothing
    int ymin = h, ymax = -1;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (a8[(size_t)y * w + x]) { if (y < ymin) ymin = y; ymax = y; break; }
    if (ymax < 0) { free(a8); return c; }
    int y0 = ymin - pad < 0 ? 0 : ymin - pad, y1 = ymax + pad + 1 > h ? h : ymax + pad + 1;
    h = y1 - y0;
    memmove(a8, a8 + (size_t)y0 * w, (size_t)h * w);
    c.x = (int)(cx - w / 2.f);
    c.y = (int)(top - (ymin - y0));
    c.w = w; c.h = h;
    c.digits_top = (ymin - y0);
    c.digits_h = ymax - ymin + 1;
    float* A = malloc(sizeof(float) * (size_t)w * h);
    float* B = malloc(sizeof(float) * (size_t)w * h);   // a narrow blur: the rim
    float* N = malloc(sizeof(float) * (size_t)w * h);   // a wide blur: how the glass bends
    float* S = malloc(sizeof(float) * (size_t)w * h);   // the shadow
    for (int i = 0; i < w * h; i++) A[i] = B[i] = N[i] = S[i] = a8[i] / 255.f;
    free(a8);
    int br = (int)(size * 0.008f + 0.5f);
    if (br < 1) br = 1;
    fblur(B, w, h, br);
    fblur(N, w, h, (int)(size * 0.025f + 1));
    fblur(S, w, h, (int)(size * 0.04f + 1));
    float bend = size * 0.6f;
    c.surf = plutovg_surface_create(w, h);
    uint32_t* o = (uint32_t*)plutovg_surface_get_data(c.surf);
    int ost = plutovg_surface_get_stride(c.surf) / 4;
    const uint32_t* bw = (const uint32_t*)plutovg_surface_get_data(wall_lock);
    double cover = 0, area = 0;
    int sdy = (int)(size * 0.02f) + 1;
    float dh = c.digits_h > 0 ? (float)c.digits_h : 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            float a = A[i];
            float sh = y >= sdy ? S[i - (size_t)sdy * w] * 0.13f : 0;
            if (a <= 0.002f) {
                uint32_t al = (uint32_t)(sh * (1 - a) * 255 + 0.5f);
                o[(size_t)y * ost + x] = al << 24;
                continue;
            }
            // the glass bends what is behind it, most near its edges
            int xl = x > 0 ? x - 1 : x, xr = x + 1 < w ? x + 1 : x;
            float nx = (N[(size_t)y * w + xr] - N[(size_t)y * w + xl]) * 0.5f;
            float ny = ((y + 1 < h ? N[i + w] : N[i]) - (y > 0 ? N[i - w] : N[i])) * 0.5f;
            int sx = (int)clampf(c.x + x - nx * bend, 0, SW - 1), syy = (int)clampf(c.y + y - ny * bend, 0, SH - 1);
            uint32_t p = bw[(size_t)syy * SW + sx];
            float r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            float L = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = L + (r - L) * 1.2f; g = L + (g - L) * 1.2f; b = L + (b - L) * 1.2f;
            // a clear body, a little lighter at the top: the picture lifted toward white
            float lift = fc->lift_t - (fc->lift_t - fc->lift_b) * clampf((y - c.digits_top) / dh, 0, 1);
            r += (255 - r) * lift; g += (255 - g) * lift; b += (255 - b) * lift;
            // a thin rim: bright where the edge faces the light (top left), fainter opposite
            float gx = (B[(size_t)y * w + xr] - B[(size_t)y * w + xl]) * 0.5f;
            float gy = ((y + 1 < h ? B[i + w] : B[i]) - (y > 0 ? B[i - w] : B[i])) * 0.5f;
            float nl = sqrtf(gx * gx + gy * gy) + 1e-6f;
            float face = (gx * 0.6f + gy * 0.8f) / nl;
            float rim = clampf((0.9f - B[i]) * 2.5f, 0, 1) * a;
            float lit = face > 0 ? 0.75f * face * face : 0.35f * face * face;
            float add = rim * (0.18f + lit) * 255;
            r = clampf(r + add, 0, 255); g = clampf(g + add, 0, 255); b = clampf(b + add, 0, 255);
            float al = a + sh * (1 - a);
            o[(size_t)y * ost + x] = ((uint32_t)(al * 255 + 0.5f) << 24) | ((uint32_t)(r * a + 0.5f) << 16) | ((uint32_t)(g * a + 0.5f) << 8) | (uint32_t)(b * a + 0.5f);
            area += a;
            int X = c.x + x, Y = c.y + y;
            if (dmask && X >= 0 && X < SW && Y >= 0 && Y < SH) cover += a * dmask[(size_t)Y * SW + X] / 255.0;
        }
    c.cover = area > 0 ? (float)(cover / area) : 0;
    free(A); free(B); free(N); free(S);
    return c;
}

void lock_clock_free(lock_clock_t* c) {
    if (c->surf) plutovg_surface_destroy(c->surf);
    c->surf = NULL;
}

// --- The scene: the sky, the clock, the subject -----------------------------------
static inline int clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }

void lock_clock_draw(const lock_clock_t* c, float cdx, float cdy, float cscale, float calpha) {
    if (!(c && c->surf && calpha > 0.01f)) return;
    {
        plutovg_matrix_t m;
        float cx = c->x + c->w / 2.f + cdx, cy = c->y + c->digits_top + cdy;
        plutovg_matrix_init_translate(&m, cx, cy);
        plutovg_matrix_scale(&m, cscale, cscale);
        plutovg_matrix_translate(&m, -c->w / 2.f, -(float)c->digits_top);
        plutovg_canvas_save(cv);
        plutovg_canvas_set_opacity(cv, calpha);
        plutovg_canvas_set_texture(cv, c->surf, PLUTOVG_TEXTURE_TYPE_PLAIN, 1.0f, &m);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_rect(cv, cx - c->w / 2.f * cscale, cy - c->digits_top * cscale, c->w * cscale, c->h * cscale);
        plutovg_canvas_fill(cv);
        plutovg_canvas_restore(cv);
    }
}

void lock_scene(float bgx, float bgy, const lock_clock_t* c, float cdx, float cdy, float cscale, float calpha) {
    const uint32_t* w = (const uint32_t*)plutovg_surface_get_data(wall_scene);
    int use_depth = dmask && c && c->cover < 0.35f;
    int bx = (int)lroundf(bgx), by = (int)lroundf(bgy);
    rect_t r = clip;
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t* src = w + (size_t)clampi(y - by, 0, SH - 1) * SW;
        uint32_t* d = fb + (size_t)y * SW;
        if (bx == 0) memcpy(d + r.x, src + r.x, (size_t)r.w * 4);
        else for (int x = r.x; x < r.x + r.w; x++) d[x] = src[clampi(x - bx, 0, SW - 1)];
    }
    lock_clock_draw(c, cdx, cdy, cscale, calpha);
    if (!use_depth || !c->surf) return;
    // the subject again, over the clock, only where the clock is
    float cx = c->x + c->w / 2.f + cdx, cy = c->y + c->digits_top + cdy;
    rect_t cr = rect_and(R((int)(cx - c->w / 2.f * cscale) - 1, (int)(cy - c->digits_top * cscale) - 1, (int)(c->w * cscale) + 3, (int)(c->h * cscale) + 3), r);
    for (int y = cr.y; y < cr.y + cr.h; y++) {
        int sy = clampi(y - by, 0, SH - 1);
        if (sy < dtop) continue;
        const uint8_t* mrow = dmask + (size_t)sy * SW;
        const uint32_t* srow = w + (size_t)sy * SW;
        uint32_t* d = fb + (size_t)y * SW;
        for (int x = cr.x; x < cr.x + cr.w; x++) {
            int sx = clampi(x - bx, 0, SW - 1);
            uint32_t a = mrow[sx];
            if (!a) continue;
            uint32_t s = srow[sx];
            if (a >= 255) { d[x] = s; continue; }
            uint32_t dd = d[x], ia = 255 - a;
            d[x] = 0xFF000000u | ((((s >> 16) & 255) * a + ((dd >> 16) & 255) * ia) / 255 << 16)
                 | ((((s >> 8) & 255) * a + ((dd >> 8) & 255) * ia) / 255 << 8) | (((s & 255) * a + (dd & 255) * ia) / 255);
        }
    }
}

// the blurred wallpaper over what is drawn, at k, darkened by dim
void lock_veil(float k, float dim) {
    const uint32_t* b = (const uint32_t*)plutovg_surface_get_data(wall_lock);
    uint32_t a = (uint32_t)(clampf(k, 0, 1) * 256), m = (uint32_t)((1 - clampf(dim, 0, 1)) * 256);
    rect_t r = clip;
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t* d = fb + (size_t)y * SW;
        const uint32_t* s = b + (size_t)y * SW;
        // a 4 x 4 ordered dither: the blur's smooth sky shows no bands
        static const uint8_t bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
        const uint8_t* br = bayer + (y & 3) * 4;
        for (int x = r.x; x < r.x + r.w; x++) {
            uint32_t p = d[x], q = s[x], dz = br[x & 3] * 16;
            uint32_t rr = (((((q >> 16) & 255) * a + ((p >> 16) & 255) * (256 - a)) >> 8) * m + dz) >> 8;
            uint32_t gg = (((((q >> 8) & 255) * a + ((p >> 8) & 255) * (256 - a)) >> 8) * m + dz) >> 8;
            uint32_t bb = ((((q & 255) * a + (p & 255) * (256 - a)) >> 8) * m + dz) >> 8;
            d[x] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
        }
    }
}
