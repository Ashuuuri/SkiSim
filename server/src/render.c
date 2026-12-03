// VGA drawing on core 1: the game screen, seen from behind the rider.
//
// Look: a snowy run at sunset in a low-poly cartoon style. The VGA output
// has only 16 fixed colours, so soft colours are made by mixing two of them
// in a 2x2 pattern (see "Tones" below): pink-white snow in the light,
// lavender-blue snow in the shade, a peach-to-pink sky, faceted mountains and
// trees with a lit and a shaded side.
//
// The whole picture is redrawn every frame into the back buffer (the VGA
// driver runs double-buffered at 30 fps), so everything can move:
//  - the camera follows the rider across the run (smoothed);
//  - the run bends left and right as you go down (a visual curve that grows
//    with distance, like a road in a racing game);
//  - light and dark bands on the snow stream towards you at the real speed;
//  - mountains, ridges and the tree line scroll at different rates (parallax);
//  - snow falls past the camera.
// The curve and camera are only how the scene is shown: the game (core 0)
// still works in run coordinates, so scoring is unchanged.
//
// Perspective: a point z metres ahead and x across the run (-1 left edge ..
// +1 right edge) lands at
//     s  = 1 / (z / Z_SCALE + 1)                    (1 at the rider, small far away)
//     sy = HORIZON + (GROUND_Y - HORIZON) * s       (screen row)
//     hw = HW_TOP + (HW_BOT - HW_TOP) * s           (half-width of the run on that row)
//     sx = CX + (x - cam_x) * hw + bend(z)
// with bend(z) = curve * (z / Z_FAR_M)^2 * BEND_PX.
//
// tools/render_preview builds this file on a laptop and saves frames as PNG,
// so drawing changes can be checked without flashing a Pico.

#include "render.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/sync.h"

#include "vga16_graphics_v3.h"
#include "audio.h"
#include "config.h"

// Screen layout
#define SCR_W        640
#define SCR_H        480
#define HORIZON      150         // foot of the mountains across the valley
#define GROUND_Y     446         // screen row of the rider's board
#define CX           320
#define HW_TOP       46.0f       // half-width of the run at the crest
#define HW_BOT       285.0f      // half-width of the run at the rider
#define Z_SCALE      5.0f        // metres per perspective step

// Camera and curves
#define CAM_FOLLOW   0.70f       // camera follows this share of the rider's offset
#define CAM_SMOOTH   0.15f       // per frame: how fast the camera catches up
#define Z_FAR_M      60.0f       // farthest visible distance (matches game.c)
#define BEND_PX      300.0f      // sideways shift of the run at Z_FAR_M for curve = 1
#define STRIPE_M     4.0f        // length of one light or dark band on the snow
#define BANDS_MAX_Z  34.0f       // beyond this the bands would shimmer: haze instead

// Downhill terrain
#define CAM_H        2.5f        // camera height above the snow, metres
#define K_PROJ       ((GROUND_Y - HORIZON) * Z_SCALE / CAM_H)
#define BUMP_A1      0.9f        // rolling bumps along the run, metres
#define BUMP_A2      0.6f
#define DROP_Z       19.0f       // past this the run falls away over a crest ...
#define DROP_K       0.012f      // ... this steeply (metres per metre squared)
#define VALLEY_H     110         // rows of valley floor drawn below the horizon

// ---------------------------------------------------------------------------
// Tones: a solid colour, or two colours mixed in a 2x2 pattern.
// MIX(a, b, n) shows b on n of every 4 pixels (n = 0..4) and a on the rest.
// ---------------------------------------------------------------------------
#define MIX(a, b, n)   (0x1000 | (a) | ((b) << 4) | ((n) << 8))

// Snow
#define SNOW_SUN     MIX(WHITE, LIGHT_PINK, 2)      // pink-white, in the sun (pure WHITE looks mint)
#define SNOW_SUN2    MIX(WHITE, LIGHT_PINK, 3)      // slightly pinker band
#define SNOW_HAZE    MIX(LIGHT_PINK, WHITE, 1)      // far away, towards the sky colour
#define SNOW_SHADE   MIX(LIGHT_PINK, BLUE, 1)       // lavender, a slope facing away
#define SNOW_SHADE2  MIX(LIGHT_PINK, BLUE, 2)       // darker band
#define SHADOW       MIX(LIGHT_PINK, BLUE, 3)       // cast shadows on snow
#define GROOVE       MIX(LIGHT_PINK, BLUE, 2)
// Mountains and forest
#define MTN_SUN      LIGHT_PINK
#define MTN_SHADE    MIX(LIGHT_PINK, PINK, 2)
#define CAP_SUN      WHITE
#define CAP_SHADE    MIX(WHITE, LIGHT_PINK, 3)
#define RIDGE_SUN    MIX(PINK, BLUE, 1)
#define RIDGE_SHADE  MIX(PINK, BLUE, 3)
#define FOREST       MIX(DARK_GREEN, DARK_BLUE, 2)
// Trees
#define PINE_SUN     MIX(DARK_GREEN, MED_GREEN, 1)
#define PINE_SHADE   MIX(DARK_GREEN, BLACK, 1)
#define PINE_SNOW    WHITE
#define PINE_SNOW_SH MIX(LIGHT_PINK, BLUE, 1)
// Obstacles and the chairlift
#define ROCK_SUN     MIX(BLACK, LIGHT_PINK, 3)
#define ROCK_MID     MIX(BLACK, LIGHT_PINK, 2)
#define ROCK_SHADE   MIX(BLACK, PINK, 1)
#define LIFT_STEEL   MIX(BLACK, LIGHT_PINK, 1)
#define LIFT_STEEL_LIT MIX(BLACK, LIGHT_PINK, 3)
// Rider
#define JACKET       MIX(LIGHT_BLUE, CYAN, 1)
#define JACKET_SH    MIX(BLUE, DARK_BLUE, 1)
#define JACKET_BAND  MIX(DARK_BLUE, BLACK, 1)
#define PANTS        MIX(BLACK, LIGHT_PINK, 1)
#define PANTS_SH     MIX(BLACK, PINK, 1)
#define BOOT         BLACK
#define GLOVE        BLACK
#define PACK         DARK_ORANGE
#define PACK_SH      MIX(DARK_ORANGE, RED, 2)
#define HELMET       WHITE
#define HELMET_SH    MIX(LIGHT_PINK, BLUE, 1)
#define STRAP        ORANGE
#define BOARD_TOP    MIX(RED, DARK_ORANGE, 2)
// HUD
#define CARD         WHITE
#define INK          DARK_BLUE

// ---------------------------------------------------------------------------
// Snapshot hand-over from core 0
// ---------------------------------------------------------------------------
static critical_section_t lock;
static render_frame_t shared;
static render_frame_t f;            // core 1's private copy

void render_init(void) {
    critical_section_init(&lock);
    memset(&shared, 0, sizeof shared);
}

void render_publish(const render_frame_t *src) {
    critical_section_enter_blocking(&lock);
    shared = *src;
    critical_section_exit(&lock);
}

static void take_snapshot(void) {
    critical_section_enter_blocking(&lock);
    f = shared;
    critical_section_exit(&lock);
}

// ---------------------------------------------------------------------------
// Drawing into the back buffer
//
// The driver packs two pixels per byte (even x = low nibble, odd x = high).
// A 2x2 mix pattern is the same for every byte of a row, so every span,
// solid or mixed, is one memset plus at most two half bytes.
// ---------------------------------------------------------------------------
extern char *current_draw_buffer;   // set by the driver's DMA at each swap
extern int start_flag;              // set by the driver when a new frame may be drawn
static uint8_t *fb;                 // back buffer for the frame being drawn

static inline void put_span2(int y, int xa, int xb, uint8_t lo, uint8_t hi) {
    uint8_t *row = fb + 320 * y;
    int x = xa;
    if (x & 1) { row[x >> 1] = (uint8_t)((row[x >> 1] & 0x0F) | (hi << 4)); x++; }
    int xe = xb;
    if (!(xe & 1)) { row[xe >> 1] = (uint8_t)((row[xe >> 1] & 0xF0) | lo); xe--; }
    if (x <= xe) memset(row + (x >> 1), lo | (hi << 4), (size_t)((xe - x + 1) >> 1));
}

// One span in a tone, no clipping (callers keep 0 <= xa <= xb < SCR_W)
static inline void put_tone(int y, int xa, int xb, int tone) {
    if (!(tone & 0x1000)) { put_span2(y, xa, xb, (uint8_t)tone, (uint8_t)tone); return; }
    uint8_t a = tone & 15, b = (tone >> 4) & 15;
    int n = (tone >> 8) & 7;
    // 2x2 ordered pattern: thresholds 0 2 / 3 1
    int te = (y & 1) ? 3 : 0, to = (y & 1) ? 1 : 2;
    put_span2(y, xa, xb, te < n ? b : a, to < n ? b : a);
}

// Clip window; drawing outside it is skipped
static int clip_x0 = 0, clip_y0 = 0, clip_x1 = SCR_W - 1, clip_y1 = SCR_H - 1;

static void set_clip(int x0, int y0, int x1, int y1) {
    clip_x0 = x0 < 0 ? 0 : x0;
    clip_y0 = y0 < 0 ? 0 : y0;
    clip_x1 = x1 > SCR_W - 1 ? SCR_W - 1 : x1;
    clip_y1 = y1 > SCR_H - 1 ? SCR_H - 1 : y1;
}
static void clip_from(int y0) { set_clip(0, y0, SCR_W - 1, SCR_H - 1); }

static void hspan(int y, int xa, int xb, int tone) {
    if (y < clip_y0 || y > clip_y1) return;
    if (xa > xb) { int t = xa; xa = xb; xb = t; }
    if (xa < clip_x0) xa = clip_x0;
    if (xb > clip_x1) xb = clip_x1;
    if (xb < xa) return;
    put_tone(y, xa, xb, tone);
}

static void rect(int x, int y, int w, int h, int tone) {
    int j0 = y < clip_y0 ? clip_y0 : y, j1 = y + h - 1 > clip_y1 ? clip_y1 : y + h - 1;
    for (int j = j0; j <= j1; j++) hspan(j, x, x + w - 1, tone);
}

static void disc(int cx, int cy, int r, int tone) {
    if (r < 1) { hspan(cy, cx, cx, tone); return; }
    int d0 = clip_y0 - cy > -r ? clip_y0 - cy : -r, d1 = clip_y1 - cy < r ? clip_y1 - cy : r;
    for (int dy = d0; dy <= d1; dy++) {
        int q = r * r - dy * dy, dx = (int)sqrtf((float)q);
        hspan(cy + dy, cx - dx, cx + dx, tone);
    }
}

static void ellipse(int cx, int cy, int rx, int ry, int tone) {
    if (ry < 1) { hspan(cy, cx - rx, cx + rx, tone); return; }
    for (int dy = -ry; dy <= ry; dy++) {
        float t = 1.0f - (float)(dy * dy) / (float)(ry * ry);
        int dx = (int)(rx * sqrtf(t > 0 ? t : 0));
        hspan(cy + dy, cx - dx, cx + dx, tone);
    }
}

static void tri(float x0, float y0, float x1, float y1, float x2, float y2, int tone) {
    float t;
    if (y1 < y0) { t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    if (y2 < y0) { t = x0; x0 = x2; x2 = t; t = y0; y0 = y2; y2 = t; }
    if (y2 < y1) { t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }
    if (y2 - y0 < 0.5f) return;
    int ya = (int)ceilf(y0), yb = (int)y2;
    if (ya < clip_y0) ya = clip_y0;
    if (yb > clip_y1) yb = clip_y1;
    if (ya > yb) return;
    // edge slopes in 16.16 fixed point: three divisions per triangle, not per row
    int32_t s02 = (int32_t)((x2 - x0) * 65536.0f / (y2 - y0));
    int32_t s01 = (y1 - y0 < 0.5f) ? 0 : (int32_t)((x1 - x0) * 65536.0f / (y1 - y0));
    int32_t s12 = (y2 - y1 < 0.5f) ? 0 : (int32_t)((x2 - x1) * 65536.0f / (y2 - y1));
    int32_t fx0 = (int32_t)(x0 * 65536.0f), fx1 = (int32_t)(x1 * 65536.0f);
    int32_t fy0 = (int32_t)(y0 * 65536.0f), fy1 = (int32_t)(y1 * 65536.0f);
    int y1i = (int)ceilf(y1);
    for (int y = ya; y <= yb; y++) {
        int32_t dy0 = (y << 16) - fy0;
        int32_t xa = fx0 + (int32_t)(((int64_t)s02 * dy0) >> 16);
        int32_t xb;
        if (y < y1i) xb = (y1 - y0 < 0.5f) ? fx1 : fx0 + (int32_t)(((int64_t)s01 * dy0) >> 16);
        else         xb = (y2 - y1 < 0.5f) ? fx1 : fx1 + (int32_t)(((int64_t)s12 * ((y << 16) - fy1)) >> 16);
        hspan(y, xa >> 16, xb >> 16, tone);
    }
}

static void quad(float ax, float ay, float bx, float by, float cx, float cy,
                 float dx, float dy, int tone) {
    tri(ax, ay, bx, by, cx, cy, tone);
    tri(ax, ay, cx, cy, dx, dy, tone);
}

// Thick line with round ends, any direction
static void thick(float x0, float y0, float x1, float y1, float w, int tone) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    int r = (int)(w * 0.5f);
    if (len >= 0.5f) {
        float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
        quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, tone);
    }
    if (r >= 2) { disc((int)x0, (int)y0, r, tone); disc((int)x1, (int)y1, r, tone); }
}

// Rounded rectangle (HUD cards)
static void round_rect(int x, int y, int w, int h, int r, int tone) {
    rect(x + r, y, w - 2 * r, h, tone);
    rect(x, y + r, r, h - 2 * r, tone);
    rect(x + w - r, y + r, r, h - 2 * r, tone);
    disc(x + r, y + r, r, tone);
    disc(x + w - r - 1, y + r, r, tone);
    disc(x + r, y + h - r - 1, r, tone);
    disc(x + w - r - 1, y + h - r - 1, r, tone);
}

static void text(int x, int y, const char *s, char fg, char bg) {
    drawTextVGA437((short)(x & ~1), (short)y, (char *)s, fg, bg);        // 8x16
}
static void big_text(int x, int y, const char *s, char fg, char bg) {
    drawTextGrotesk32((short)(x & ~1), (short)y, (char *)s, fg, bg);     // 16x32
}

static float maxf(float a, float b) { return a > b ? a : b; }

// ---------------------------------------------------------------------------
// Camera: where the run is on screen this frame
// ---------------------------------------------------------------------------
static float cam_x;          // camera position across the run (-1 .. +1), smoothed
static float curve;          // how much the run bends ahead (-1 left .. +1 right)
static float dist_m;         // distance travelled this run, metres
static float pan;            // sideways scroll of the far scenery, pixels
static float elev0;          // terrain height under the rider

// The run bends left and right along its length; a smooth, endless mix of two waves
static float curve_at(float d) {
    return 0.60f * sinf(d * 0.0419f) + 0.30f * sinf(d * 0.113f + 1.3f);
}

static inline float bend(float z) {
    float q = z / Z_FAR_M;
    return curve * q * q * BEND_PX;
}

// Terrain height along the run (metres, relative to the plane of the slope):
// rolling bumps, so the run rises to crests and drops into dips as you go.
static float terrain_at(float d) {
    return BUMP_A1 * sinf(d * 0.160f) + BUMP_A2 * sinf(d * 0.071f + 2.0f);
}

// Height of the snow z metres ahead, relative to the rider. Past DROP_Z the
// slope falls away more and more steeply, so the run disappears over a crest
// with the valley far below: the feeling of standing at the top of a descent.
static float elev(float z) {
    float e = terrain_at(dist_m + z) - elev0;
    if (z > DROP_Z) { float q = z - DROP_Z; e -= DROP_K * q * q; }
    return e;
}

// Screen row of a point on the snow z metres ahead
static inline float ground_y(float z) {
    return HORIZON + K_PROJ * (CAM_H - elev(z)) / (z + Z_SCALE);
}

static inline float half_width(float z) {
    return HW_TOP + (HW_BOT - HW_TOP) * (Z_SCALE / (z + Z_SCALE));
}

static void camera_update(void) {
    const game_view_t *g = &f.game;
    dist_m = fix2float15(g->dist);
    elev0 = terrain_at(dist_m);
    float target = fix2float15(g->skier_x) * CAM_FOLLOW;
    cam_x += (target - cam_x) * CAM_SMOOTH;
    curve = curve_at(dist_m);
    // far scenery scrolls against the bend and the camera's sideways move
    pan = -curve * 200.0f - cam_x * 90.0f;
}

static bool project(fix15 xw, fix15 zw, float *sx, float *sy, float *k) {
    float z = fix2float15(zw);
    if (z < -0.9f) return false;
    float hw = half_width(z);
    *sy = ground_y(z);
    *sx = CX + (fix2float15(xw) - cam_x) * hw + bend(z);
    *k = hw / HW_BOT;                 // size factor: 1 at the rider
    return *sy < SCR_H + 60;
}

// ---------------------------------------------------------------------------
// Background
// ---------------------------------------------------------------------------
#define PANO_W 960                    // the scenery repeats every PANO_W pixels

// Sunset sky: pink at the top, peach, then a pale glow along the horizon
static void draw_sky(void) {
    static const struct { short y_end; int tone; } bands[] = {
        {  18, MIX(PINK, LIGHT_PINK, 1) }, {  36, MIX(PINK, LIGHT_PINK, 2) },
        {  54, MIX(PINK, LIGHT_PINK, 3) }, {  76, LIGHT_PINK },
        {  98, MIX(LIGHT_PINK, YELLOW, 1) }, { 122, MIX(LIGHT_PINK, YELLOW, 2) },
        { 146, MIX(LIGHT_PINK, YELLOW, 1) }, { HORIZON + 1, MIX(LIGHT_PINK, WHITE, 2) },
    };
    int y = 0;
    for (unsigned i = 0; i < sizeof bands / sizeof bands[0]; i++)
        for (; y < bands[i].y_end; y++) put_tone(y, 0, SCR_W - 1, bands[i].tone);
}

// Low-poly mountain: a sunlit face on the left, a shaded face on the right,
// and a snow cap split the same way.
static void mountain(float px, float py, float hw, float split, int sun, int shade,
                     int cap_sun, int cap_shade, float cap) {
    float bx = px + hw * split;                   // where the ridge line meets the ground
    tri(px, py, px - hw, HORIZON, bx, HORIZON, sun);
    tri(px, py, bx, HORIZON, px + hw, HORIZON, shade);
    if (cap > 0) {
        float cy = py + (HORIZON - py) * cap;
        float lx = px - hw * cap, rx = px + hw * cap, mx = px + (bx - px) * cap;
        // jagged lower edge of the cap
        tri(px, py, lx, cy, mx, cy + 6, cap_sun);
        tri(px, py, mx, cy + 6, rx, cy - 3, cap_shade);
    }
}

// x of a scenery item at panorama position p, scrolled by factor * pan
static float scroll_x(float p, float factor) {
    float x = fmodf(p + pan * factor, (float)PANO_W);
    if (x < -120.0f) x += PANO_W;
    if (x > SCR_W + 120.0f) x -= PANO_W;
    return x;
}

// Chalet in the valley: walls, a snowy roof, warm windows
static void chalet(float x, float y, float s) {
    float w = 26 * s, h = 14 * s;
    rect((int)(x - w / 2), (int)(y - h), (int)w, (int)h, MIX(DARK_ORANGE, BLACK, 1));
    rect((int)(x - w / 2), (int)(y - h), (int)(w * 0.45f), (int)h, DARK_ORANGE);
    quad(x - w * 0.62f, y - h + 1, x + w * 0.62f, y - h + 1, x + w * 0.4f, y - h - 9 * s,
         x - w * 0.4f, y - h - 9 * s, WHITE);
    tri(x - w * 0.4f, y - h - 9 * s, x + w * 0.4f, y - h - 9 * s, x, y - h - 13 * s, CAP_SHADE);
    int win = (int)maxf(1, 3 * s);
    for (int i = -1; i <= 1; i++) rect((int)(x + i * w * 0.28f) - win / 2, (int)(y - h * 0.65f), win, win, YELLOW);
}

static void draw_scenery(void) {
    clip_from(0);
    // far mountains across the valley: slowest layer, hazy pink
    static const short far_peaks[][4] = {     // panorama x, peak y, half width, split*100
        { 60, 92, 170, 25 }, { 250, 104, 150, 10 }, { 430, 82, 190, 30 }, { 650, 100, 160, 15 },
        { 830, 88, 175, 20 },
    };
    for (unsigned i = 0; i < sizeof far_peaks / sizeof far_peaks[0]; i++) {
        for (int rep = -1; rep <= 1; rep++) {
            float px = far_peaks[i][0] + pan * 0.25f + rep * PANO_W;
            if (px < -250 || px > SCR_W + 250) continue;
            mountain(px, far_peaks[i][1], far_peaks[i][2], far_peaks[i][3] / 100.0f,
                     MTN_SUN, MTN_SHADE, CAP_SUN, CAP_SHADE, 0.34f);
        }
    }
    // nearer ridges, a little darker and faster
    static const short ridges[][4] = {
        { 0, 134, 150, 20 }, { 210, 128, 130, 0 }, { 400, 138, 160, 25 }, { 590, 126, 140, 10 },
        { 780, 132, 150, 20 },
    };
    for (unsigned i = 0; i < sizeof ridges / sizeof ridges[0]; i++) {
        for (int rep = -1; rep <= 1; rep++) {
            float px = ridges[i][0] + pan * 0.55f + rep * PANO_W;
            if (px < -250 || px > SCR_W + 250) continue;
            mountain(px, ridges[i][1], ridges[i][2], ridges[i][3] / 100.0f,
                     RIDGE_SUN, RIDGE_SHADE, CAP_SHADE, SNOW_SHADE, 0.22f);
        }
    }

    // the valley far below: hazy snowfields, forest, a village with a lift
    // valley floor in the evening shade: bluer and flatter than the run
    for (int y = HORIZON + 1; y < HORIZON + VALLEY_H; y++)
        put_tone(y, 0, SCR_W - 1, y < HORIZON + 30 ? MIX(LIGHT_PINK, BLUE, 2) : MIX(LIGHT_PINK, BLUE, 1));
    for (int i = 0; i < PANO_W / 9; i++) {                // forest at the foot of the ridges
        float tx = scroll_x(i * 9.0f, 0.8f);
        if (tx < -8 || tx > SCR_W + 8) continue;
        float h = 8.0f + (float)((i * 37) % 7) * 1.6f;
        tri(tx - 4, HORIZON + 2, tx + 4, HORIZON + 2, tx, HORIZON + 2 - h, FOREST);
    }
    rect(0, HORIZON - 1, SCR_W, 4, FOREST);
    // clumps of small pines on the valley floor
    static const short woods[][3] = { { 40, 34, 9 }, { 270, 40, 12 }, { 500, 32, 8 }, { 740, 38, 11 } };
    for (unsigned i = 0; i < sizeof woods / sizeof woods[0]; i++) {
        for (int t = 0; t < woods[i][2]; t++) {
            float x = scroll_x(woods[i][0] + t * 7.0f + (t * 13 % 5), 1.0f);
            float y = HORIZON + woods[i][1] + (t * 7 % 3) * 2;
            float h = 9 + (t * 5 % 4) * 2;
            tri(x - 4, y, x + 4, y, x, y - h, PINE_SHADE);
            tri(x - 4, y, x, y, x, y - h, PINE_SUN);
        }
    }
    static const short houses[][3] = {        // panorama x, y below horizon, size*10
        { 120, 26, 10 }, { 150, 30, 12 }, { 182, 25, 9 }, { 400, 30, 11 }, { 432, 26, 9 },
        { 640, 31, 12 }, { 672, 27, 10 }, { 880, 29, 11 },
    };
    for (unsigned i = 0; i < sizeof houses / sizeof houses[0]; i++) {
        float x = scroll_x(houses[i][0], 1.0f);
        if (x < -30 || x > SCR_W + 30) continue;
        chalet(x, HORIZON + houses[i][1], houses[i][2] / 10.0f);
    }
    // a chairlift line climbing out of the village
    float lx0 = scroll_x(160, 1.0f), lx1 = lx0 + 150;
    if (lx0 > -200 && lx0 < SCR_W + 60) {
        thick(lx0, HORIZON + 22, lx1, HORIZON - 30, 1, BLACK);
        for (int i = 0; i <= 3; i++) {
            float t = i / 3.0f, x = lx0 + (lx1 - lx0) * t, y = HORIZON + 22 - 52 * t;
            rect((int)x, (int)y, 2, (int)(10 - 3 * t) + 4, MIX(BLACK, LIGHT_PINK, 2));
        }
    }
}

// The snow, drawn from the rider outwards. Every step ahead lands on a
// screen row; where the terrain rises the rows above get this step's snow,
// and where it drops away behind a crest nothing is drawn (the crest hides
// it). crest[] remembers, for each step, the highest row drawn so far, so
// objects behind a crest can be cut off at it.
#define CREST_MAX 400
static float crest_z[CREST_MAX];
static short crest_y[CREST_MAX];
static int   n_crest;

static void snow_row(int y, float z) {
    float hw = half_width(z);
    float c = CX - cam_x * hw + bend(z);
    int xl = (int)(c - hw), xr = (int)(c + hw);
    int lip = (int)maxf(1.0f, hw * 0.05f);          // shaded lip where the run is cut in

    bool far  = z >= BANDS_MAX_Z;
    bool band = !far && (((int)floorf((z + dist_m) / STRIPE_M)) & 1);
    int run   = far ? SNOW_HAZE : (band ? SNOW_SUN2 : SNOW_SUN);
    int left  = far ? MIX(LIGHT_PINK, BLUE, 1) : (band ? SNOW_SHADE2 : SNOW_SHADE);
    int right = far ? SNOW_HAZE : (band ? SNOW_SUN2 : MIX(WHITE, LIGHT_PINK, 1));

    hspan(y, 0, xl - lip - 1, left);
    hspan(y, xl - lip, xl - 1, SHADOW);
    hspan(y, xl, xr, run);
    hspan(y, xr + 1, xr + lip, SNOW_SHADE);
    hspan(y, xr + lip + 1, SCR_W - 1, right);
}

static void draw_snow(void) {
    clip_from(0);
    int top = SCR_H;                       // rows top..SCR_H-1 are done
    n_crest = 0;
    for (float z = -0.95f; z < Z_FAR_M + 2.0f; z += 0.012f * (z + Z_SCALE)) {
        int y = (int)ceilf(ground_y(z));
        if (y < HORIZON - 60) y = HORIZON - 60;
        if (y < top) {
            for (int r = top - 1; r >= y; r--) if (r < SCR_H) snow_row(r, z);
            top = y;
        }
        if (n_crest < CREST_MAX) { crest_z[n_crest] = z; crest_y[n_crest] = (short)top; n_crest++; }
    }
}

// Highest snow row in front of a point z metres ahead
static int crest_before(float z) {
    int lo = 0, hi = n_crest - 1, best = SCR_H;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (crest_z[mid] < z - 0.3f) { best = crest_y[mid]; lo = mid + 1; }
        else hi = mid - 1;
    }
    return best;
}

// ---------------------------------------------------------------------------
// Objects on the run
// ---------------------------------------------------------------------------
// Slalom flag on a pole: a triangle pennant pointing into the gate
static void flag_post(float sx, float sy, float k, int cloth, int cloth_sh, int dir) {
    float ph = 110 * k, pw = maxf(1, 4 * k);
    ellipse((int)(sx + 10 * k), (int)sy, (int)maxf(2, 14 * k), (int)maxf(1, 3 * k), SHADOW);
    rect((int)(sx - pw / 2), (int)(sy - ph), (int)maxf(1, pw), (int)ph, BLACK);
    float top = sy - ph, fw = 40 * k * dir, fh = 30 * k;
    tri(sx, top, sx, top + fh, sx + fw, top + fh * 0.5f, cloth);
    tri(sx, top + fh * 0.5f, sx, top + fh, sx + fw, top + fh * 0.5f, cloth_sh);
    disc((int)sx, (int)top, (int)maxf(1, 3 * k), WHITE);
}

// Low-poly pine: three tiers, each with a sunlit left half and a shaded right
// half, and snow on the tips.
static void pine(float sx, float sy, float k, bool tall) {
    float H = (tall ? 150 : 115) * k, W = 78 * k;
    ellipse((int)(sx + W * 0.45f), (int)(sy + 2 * k), (int)(W * 0.7f), (int)maxf(1, 7 * k), SHADOW);
    rect((int)(sx - 4 * k), (int)(sy - 16 * k), (int)maxf(2, 8 * k), (int)maxf(1, 16 * k), DARK_ORANGE);
    static const float tier_y[3] = { 0.10f, 0.38f, 0.64f };    // bottom of each tier (share of H)
    static const float tier_w[3] = { 1.00f, 0.76f, 0.52f };    // width of each tier
    static const float tier_h[3] = { 0.45f, 0.40f, 0.36f };    // height of each tier
    for (int i = 0; i < 3; i++) {
        float by = sy - H * tier_y[i], ty = by - H * tier_h[i], w = W * 0.5f * tier_w[i];
        tri(sx, ty, sx - w, by, sx, by + 3 * k, PINE_SUN);
        tri(sx, ty, sx, by + 3 * k, sx + w, by, PINE_SHADE);
        if (k > 0.18f) {                                       // snow on the tier tip
            float sh = H * tier_h[i] * 0.42f;
            tri(sx, ty, sx - w * 0.42f, ty + sh, sx, ty + sh - 2 * k, PINE_SNOW);
            tri(sx, ty, sx, ty + sh - 2 * k, sx + w * 0.42f, ty + sh, PINE_SNOW_SH);
        }
    }
}

// Boulder: faceted, lit from the left, with snow on top. w = half-width in pixels.
static void rock(float sx, float sy, float w) {
    float h = w * 1.1f;
    ellipse((int)(sx + w * 0.5f), (int)(sy + w * 0.05f), (int)(w * 1.35f), (int)maxf(1, w * 0.18f), SHADOW);
    float ax = sx - w, bx = sx - w * 0.55f, cx = sx + w * 0.1f, dx = sx + w * 0.75f, ex = sx + w;
    float top = sy - h;
    tri(ax, sy, bx, sy - h * 0.70f, cx, sy, ROCK_SUN);              // left facets
    tri(bx, sy - h * 0.70f, cx, top, cx, sy, ROCK_SUN);
    tri(cx, top, dx, sy - h * 0.62f, cx, sy, ROCK_MID);             // right facets
    tri(dx, sy - h * 0.62f, ex, sy, cx, sy, ROCK_SHADE);
    tri(cx, sy, ex, sy, dx, sy - h * 0.62f, ROCK_SHADE);
    // snow cap
    tri(bx, sy - h * 0.70f, cx, top, cx - w * 0.1f, sy - h * 0.60f, WHITE);
    tri(cx, top, dx, sy - h * 0.62f, cx + w * 0.2f, sy - h * 0.70f, CAP_SHADE);
}

// Snowman: three balls, shaded on the right, hat, carrot and stick arms.
static void snowman(float sx, float sy, float w) {
    float r1 = w * 0.95f, r2 = w * 0.68f, r3 = w * 0.48f;
    float c1 = sy - r1, c2 = c1 - r1 - r2 * 0.7f, c3 = c2 - r2 - r3 * 0.7f;
    ellipse((int)(sx + w * 0.6f), (int)sy, (int)(w * 1.4f), (int)maxf(1, w * 0.2f), SHADOW);
    thick(sx - r2 * 0.8f, c2, sx - r2 * 1.9f, c2 - r2 * 0.8f, maxf(1, w * 0.07f), DARK_ORANGE);
    thick(sx + r2 * 0.8f, c2, sx + r2 * 1.9f, c2 - r2 * 0.6f, maxf(1, w * 0.07f), DARK_ORANGE);
    const float rr[3] = { r1, r2, r3 }, cc[3] = { c1, c2, c3 };
    for (int i = 0; i < 3; i++) {
        disc((int)sx, (int)cc[i], (int)rr[i], SNOW_SHADE);
        disc((int)(sx - rr[i] * 0.15f), (int)(cc[i] - rr[i] * 0.1f), (int)(rr[i] * 0.85f), WHITE);
    }
    rect((int)(sx - r3 * 1.1f), (int)(c3 - r3 * 0.75f), (int)(r3 * 2.2f), (int)maxf(1, w * 0.08f), BLACK);
    rect((int)(sx - r3 * 0.7f), (int)(c3 - r3 * 1.6f), (int)(r3 * 1.4f), (int)(r3 * 0.9f), BLACK);
    rect((int)(sx - r2 * 0.7f), (int)(c2 - r2 * 0.95f), (int)(r2 * 1.4f), (int)maxf(1, w * 0.12f), RED);
}

// Chairlift tower beside the run: a steel mast with a crossbar
static void lift_tower(float sx, float sy, float k, float *tx, float *ty) {
    float H = 260 * k, w = maxf(1, 7 * k);
    ellipse((int)(sx + 14 * k), (int)sy, (int)maxf(2, 20 * k), (int)maxf(1, 4 * k), SHADOW);
    rect((int)(sx - w / 2), (int)(sy - H), (int)w, (int)H, LIFT_STEEL);
    rect((int)(sx - w / 2), (int)(sy - H), (int)maxf(1, w / 2), (int)H, LIFT_STEEL_LIT);
    rect((int)(sx - 40 * k), (int)(sy - H), (int)maxf(2, 80 * k), (int)maxf(1, 5 * k), LIFT_STEEL);
    *tx = sx; *ty = sy - H;
}

// A chair hanging from the cable, with two riders in bright jackets
static void chair(float x, float y, float k, int jacket) {
    float hang = 26 * k;
    thick(x, y, x, y + hang, maxf(1, 2 * k), BLACK);
    rect((int)(x - 12 * k), (int)(y + hang), (int)maxf(2, 24 * k), (int)maxf(1, 4 * k), LIFT_STEEL);
    disc((int)(x - 6 * k), (int)(y + hang - 6 * k), (int)maxf(1, 5 * k), jacket);
    disc((int)(x + 6 * k), (int)(y + hang - 6 * k), (int)maxf(1, 5 * k), BLUE);
    disc((int)(x - 6 * k), (int)(y + hang - 13 * k), (int)maxf(1, 3 * k), WHITE);
    disc((int)(x + 6 * k), (int)(y + hang - 13 * k), (int)maxf(1, 3 * k), YELLOW);
}

static void draw_obj(const game_obj_t *o, float *tx, float *ty) {
    float sx, sy, k;
    switch (o->kind) {
    case OBJ_DOT:                      // ruts in the snow streaming past
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        rect((int)sx, (int)sy, (int)maxf(1, 14 * k), (int)maxf(1, 2 * k), GROOVE);
        break;

    case OBJ_POLE: {                   // marker pole on the edge of the run
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        int h = (int)maxf(2, 44 * k), w = (int)maxf(1, 4 * k);
        rect((int)sx - w / 2, (int)sy - h, w, h, ORANGE);
        rect((int)sx - w / 2, (int)sy - h, w, (int)maxf(1, h / 3), RED);
        break;
    }

    case OBJ_TREE:
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        pine(sx, sy, k, o->variant != 0);
        break;

    case OBJ_ROCK: {
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        float w = fix2float15(o->half_w) * half_width(fix2float15(o->z));
        if (o->variant) snowman(sx, sy, w * 0.9f); else rock(sx, sy, w);
        break;
    }

    case OBJ_LIFT:
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        lift_tower(sx, sy, k, tx, ty);
        break;

    case OBJ_GATE: {                   // pass between the two flags
        int cloth = o->variant ? BLUE : RED;
        int cloth_sh = o->variant ? MIX(BLUE, DARK_BLUE, 2) : MIX(RED, BLACK, 1);
        float lx, ly, lk, rx, ry, rk;
        if (!project(o->x - o->half_w, o->z, &lx, &ly, &lk)) return;
        if (!project(o->x + o->half_w, o->z, &rx, &ry, &rk)) return;
        flag_post(lx, ly, lk, cloth, cloth_sh, +1);   // left flag points right, into the gate
        flag_post(rx, ry, rk, cloth, cloth_sh, -1);   // right flag points left
        break;
    }
    }
}

// Far to near, each cut off where a nearer crest hides it. Chairlift towers
// are joined by their cable, with chairs gliding along it.
static void draw_objects(uint32_t frame) {
    static uint8_t order[GAME_MAX_OBJ];
    int n = f.game.n_obj;
    for (int i = 0; i < n; i++) order[i] = (uint8_t)i;
    for (int i = 1; i < n; i++) {               // insertion sort by z, far first
        uint8_t k = order[i];
        int j = i - 1;
        while (j >= 0 && f.game.obj[order[j]].z < f.game.obj[k].z) {
            order[j + 1] = order[j]; j--;
        }
        order[j + 1] = k;
    }
    float last_tx = 0, last_ty = 0, last_k = 0;
    bool have_last = false;
    for (int i = 0; i < n; i++) {
        const game_obj_t *o = &f.game.obj[order[i]];
        float z = fix2float15(o->z);
        set_clip(0, 0, SCR_W - 1, crest_before(z));
        float tx = -1e9f, ty = 0;
        draw_obj(o, &tx, &ty);
        if (o->kind == OBJ_LIFT && tx > -1e8f) {
            float k = half_width(z) / HW_BOT;
            if (have_last) {
                clip_from(0);
                thick(last_tx, last_ty, tx, ty, maxf(1, 2 * k), BLACK);
                for (int c = 0; c < 2; c++) {      // two chairs per span, moving uphill
                    float t = fmodf(frame * 0.004f + c * 0.5f + z * 0.01f, 1.0f);
                    float kk = last_k + (k - last_k) * t;
                    chair(tx + (last_tx - tx) * t, ty + (last_ty - ty) * t, kk, c ? ORANGE : RED);
                }
            }
            last_tx = tx; last_ty = ty; last_k = k; have_last = true;
        }
    }
    clip_from(0);
}

// ---------------------------------------------------------------------------
// Falling snow: flakes drift down and slide sideways as the camera pans
// ---------------------------------------------------------------------------
#define FLAKES 70
static void draw_snowfall(uint32_t frame) {
    clip_from(0);
    float speed = fix2float15(f.game.speed);
    for (int i = 0; i < FLAKES; i++) {
        uint32_t h = (uint32_t)i * 2654435761u;
        int fall = 1 + (int)(h >> 29);                          // 1..8 px per frame
        int x = (int)((h & 1023u) + frame * ((h >> 10) & 1) - pan * (0.6f + fall * 0.1f)) % SCR_W;
        int y = (int)(((h >> 12) & 511u) + frame * fall + (uint32_t)(speed * frame * 0.05f)) % SCR_H;
        if (x < 0) x += SCR_W;
        int r = fall > 5 ? 2 : 1;
        rect(x, y, r, r, WHITE);
    }
}

// ---------------------------------------------------------------------------
// The snowboarder, seen from behind and a little above
//
// The body is built from points in its own frame (origin at the middle of
// the board, y up = negative) and then tilted as a whole: into the turn while
// riding, or over onto its side after a crash. Every part has a sunlit left
// side and a shaded right side.
// ---------------------------------------------------------------------------
static int rider_x(void) {
    return CX + (int)((fix2float15(f.game.skier_x) - cam_x) * HW_BOT);
}

// Carve line: where the board has been over the last metre or so
#define CARVE_N 40
static float carve_d[CARVE_N], carve_x[CARVE_N];
static int   carve_n;

static void carve_update(void) {
    if (f.game.state != GS_RUN) { carve_n = 0; return; }
    float d = fix2float15(f.game.dist), x = fix2float15(f.game.skier_x);
    if (carve_n > 0 && d < carve_d[0] - 0.5f) carve_n = 0;           // new run
    if (carve_n > 0 && d - carve_d[0] < 0.04f && fabsf(x - carve_x[0]) < 0.002f) return;
    memmove(&carve_d[1], &carve_d[0], sizeof carve_d[0] * (CARVE_N - 1));
    memmove(&carve_x[1], &carve_x[0], sizeof carve_x[0] * (CARVE_N - 1));
    carve_d[0] = d; carve_x[0] = x;
    if (carve_n < CARVE_N) carve_n++;
}

static void slope_point(float x, float z, float *sx, float *sy) {
    *sy = ground_y(z);
    *sx = CX + (x - cam_x) * half_width(z) + bend(z);
}

static void draw_carve(void) {
    if (carve_n < 2) return;
    float d0 = carve_d[0];
    float px, py;
    slope_point(carve_x[0], 0, &px, &py);
    for (int i = 1; i < carve_n; i++) {
        float back = d0 - carve_d[i];
        if (back > 1.2f) break;
        float qx, qy;
        slope_point(carve_x[i], -back, &qx, &qy);
        thick(px, py, qx, qy, 6, GROOVE);
        px = qx; py = qy;
        if (py > SCR_H) break;
    }
}

// Body frame -> screen
static float rb_x, rb_y, rb_c, rb_s;
static inline float RX(float x, float y) { return rb_x + x * rb_c - y * rb_s; }
static inline float RY(float x, float y) { return rb_y + x * rb_s + y * rb_c; }
static void b_line(float x0, float y0, float x1, float y1, float w, int tone) {
    thick(RX(x0, y0), RY(x0, y0), RX(x1, y1), RY(x1, y1), w, tone);
}
static void b_quad(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, int tone) {
    quad(RX(ax, ay), RY(ax, ay), RX(bx, by), RY(bx, by), RX(cx, cy), RY(cx, cy), RX(dx, dy), RY(dx, dy), tone);
}
static void b_disc(float x, float y, float r, int tone) { disc((int)RX(x, y), (int)RY(x, y), (int)r, tone); }

static void draw_rider(int bx, float lean, float heading_deg, bool spray, uint32_t frame) {
    const game_view_t *g = &f.game;
    float by = GROUND_Y;
    float hr = heading_deg * 0.0174533f;
    float ux = sinf(hr), uy = -cosf(hr) * 0.40f;     // board direction on screen
    float speed = fix2float15(g->speed);
    float tuck = speed > 14.0f ? 1.0f : speed / 14.0f;   // crouch lower when fast

    // tilt: into the turn, or falling over after a crash
    float tilt = lean * 0.30f;
    bool down = g->state == GS_RUN && g->crash_ms > 0;
    if (down) {
        float t = (float)(GAME_CRASH_MS - g->crash_ms) / 260.0f;
        tilt = g->crash_side * (t > 1 ? 1 : t) * 1.30f;
        tuck = 1.0f;
    }

    if (g->state == GS_RUN) draw_carve();
    ellipse(bx + 30, (int)by + 8, (int)(fabsf(ux) * 60.0f) + 40, 11, SHADOW);

    // snow spray thrown off the edge in hard, fast turns, or a puff on a crash
    if (spray || down) {
        int side = down ? g->crash_side : (lean > 0 ? -1 : 1);
        int n = down ? 40 : 26;
        for (int i = 0; i < n; i++) {
            uint32_t h = (frame * 2654435761u) ^ (uint32_t)(i * 40503u);
            int px = bx + side * (20 + (int)(h % (down ? 110u : 60u))) - (down ? side * 40 : 0);
            int py = (int)by - 4 - (int)((h >> 8) % (down ? 80u : 44u));
            disc(px, py, 1 + (int)((h >> 16) % 4u), i & 1 ? WHITE : SNOW_SHADE);
        }
    }

    // snowboard: seen from behind, a board pointing downhill shows its tail
    // end (short and wide); one across the slope shows its full length
    float hl = 30.0f + 34.0f * fabsf(ux);            // half-length on screen
    float bw = 7.0f + 6.0f * fabsf(cosf(hr));        // half-width on screen
    float px = -uy, py = ux;                         // across the board
    float pl = sqrtf(px * px + py * py); px /= pl; py /= pl;
    quad(bx - hl * ux + bw * px, by - hl * uy + bw * py, bx + hl * ux + bw * px, by + hl * uy + bw * py,
         bx + hl * ux - bw * px, by + hl * uy - bw * py, bx - hl * ux - bw * px, by - hl * uy - bw * py, BLACK);
    disc((int)(bx + hl * ux), (int)(by + hl * uy), (int)bw, BLACK);       // rounded nose and tail
    disc((int)(bx - hl * ux), (int)(by - hl * uy), (int)bw, BLACK);
    thick(bx - hl * 0.8f * ux, by - hl * 0.8f * uy - 2, bx + hl * 0.8f * ux, by + hl * 0.8f * uy - 2,
          maxf(2, bw * 0.7f), BOARD_TOP);

    // body frame: pivot at the board, tilted
    rb_x = (float)bx; rb_y = by - 4; rb_c = cosf(tilt); rb_s = sinf(tilt);
    float c = tuck * 14.0f;                          // how far the hips drop

    // stance: sideways on the board, feet on the bindings along the board
    float fl = 22.0f;
    float lfx = -fl * ux, lfy = -fl * uy - 4, rfx = fl * ux, rfy = fl * uy - 4;
    if (lfx > rfx) { float t = lfx; lfx = rfx; rfx = t; t = lfy; lfy = rfy; rfy = t; }
    if (rfx - lfx < 10) { lfx -= 5; rfx += 5; }      // board pointing away: one foot behind the other
    float open = 0.35f + 0.65f * fabsf(ux);          // 1 = back to the camera, 0.35 = side on
    float hip_y = -64 + c, kn_y = -32 + c * 0.5f;
    float hipw = 9.0f + 7.0f * open;

    // legs: knees bent and pushed apart
    float lkx = (lfx - hipw) * 0.5f - 8 * open, rkx = (rfx + hipw) * 0.5f + 8 * open;
    b_line(lfx, lfy, lkx, kn_y, 17, PANTS);
    b_line(lkx, kn_y, -hipw, hip_y, 20, PANTS);
    b_line(rfx, rfy, rkx, kn_y, 17, PANTS_SH);
    b_line(rkx, kn_y, hipw, hip_y, 20, PANTS_SH);
    b_disc(lfx, lfy + 2, 8, BOOT);
    b_disc(rfx, rfy + 2, 8, BOOT);
    b_quad(-hipw - 6, hip_y - 6, 0, hip_y - 6, 0, hip_y + 8, -hipw - 4, hip_y + 8, PANTS);   // seat
    b_quad(0, hip_y - 6, hipw + 6, hip_y - 6, hipw + 4, hip_y + 8, 0, hip_y + 8, PANTS_SH);

    // jacket: broad when the back faces the camera, narrow side on
    float sw = 12.0f + 16.0f * open, ww = 10.0f + 9.0f * open;
    float sh_y = -114 + c * 1.5f, wa_y = hip_y - 4;
    b_quad(-ww, wa_y, 0, wa_y, 0, sh_y, -sw, sh_y + 4, JACKET);
    b_quad(0, wa_y, ww, wa_y, sw, sh_y + 4, 0, sh_y, JACKET_SH);
    b_quad(-ww, wa_y - 2, ww, wa_y - 2, ww, wa_y - 9, -ww, wa_y - 9, JACKET_BAND);   // hem band
    if (open > 0.6f) {                                                            // backpack
        float pw = 14.0f * open;
        b_quad(-pw, sh_y + 10, 0, sh_y + 8, 0, wa_y - 14, -pw + 1, wa_y - 12, PACK);
        b_quad(0, sh_y + 8, pw, sh_y + 10, pw - 1, wa_y - 12, 0, wa_y - 14, PACK_SH);
    }

    // arms held out along the board for balance, swinging a little
    float swing = down ? 0 : sinf(frame * 0.08f) * 3.0f;
    float ax = 30.0f + 22.0f * fabsf(ux), la = lean * 10.0f;
    float lhx = -ax, lhy = sh_y + 40 + la + swing, rhx = ax, rhy = sh_y + 40 - la - swing;
    b_line(-sw + 2, sh_y + 8, (lhx - sw) * 0.5f, sh_y + 26 + la * 0.5f, 13, JACKET);
    b_line((lhx - sw) * 0.5f, sh_y + 26 + la * 0.5f, lhx, lhy, 11, JACKET);
    b_line(sw - 2, sh_y + 8, (rhx + sw) * 0.5f, sh_y + 26 - la * 0.5f, 13, JACKET_SH);
    b_line((rhx + sw) * 0.5f, sh_y + 26 - la * 0.5f, rhx, rhy, 11, JACKET_SH);
    b_disc(lhx, lhy + 2, 7, GLOVE);
    b_disc(rhx, rhy + 2, 7, GLOVE);

    // collar, helmet with goggle strap
    float hd_y = sh_y - 16;
    b_disc(0, sh_y - 2, 10, JACKET_SH);
    b_disc(2, hd_y + 1, 16, HELMET_SH);
    b_disc(-1, hd_y - 1, 14, HELMET);
    b_line(-15, hd_y + 3, 15, hd_y + 3, 6, BLACK);
    b_line(-15, hd_y + 2, 15, hd_y + 2, 2, STRAP);
    b_disc(-6, hd_y - 7, 3, WHITE);                  // shine
}

// ---------------------------------------------------------------------------
// HUD: white cards floating over the scene
// ---------------------------------------------------------------------------
#define MAP_X     548
#define MAP_Y     12
#define MAP_W     80
#define MAP_H     96
#define TRAIL_N   44            // samples, one every TRAIL_STEP metres
#define TRAIL_STEP 0.75f
static float trail[TRAIL_N];
static int   trail_n;
static float trail_next;

static void trail_reset(void) { trail_n = 0; trail_next = 0; }

static void trail_update(void) {
    float d = fix2float15(f.game.dist);
    if (f.game.state != GS_RUN) return;
    if (d < trail_next - 1.0f) trail_reset();          // new run
    while (d >= trail_next) {
        memmove(&trail[1], &trail[0], sizeof trail[0] * (TRAIL_N - 1));
        trail[0] = fix2float15(f.game.skier_x);
        if (trail_n < TRAIL_N) trail_n++;
        trail_next += TRAIL_STEP;
    }
}

static void draw_map(void) {
    round_rect(MAP_X - 6, MAP_Y - 6, MAP_W + 12, MAP_H + 12, 10, CARD);
    rect(MAP_X, MAP_Y, MAP_W, MAP_H, MIX(WHITE, LIGHT_PINK, 2));
    int mx = MAP_X + MAP_W / 2, half = MAP_W / 2 - 6;
    rect(MAP_X + 5, MAP_Y, 2, MAP_H, SNOW_SHADE2);                // run edges
    rect(MAP_X + MAP_W - 7, MAP_Y, 2, MAP_H, SNOW_SHADE2);
    int ry = MAP_Y + MAP_H - 12;
    for (int i = 1; i < trail_n; i++) {
        int y0 = ry - (i - 1) * 2, y1 = ry - i * 2;
        if (y1 < MAP_Y) break;
        thick((float)(mx + trail[i - 1] * half), (float)y0, (float)(mx + trail[i] * half), (float)y1,
              2, MED_GREEN);
    }
    int rx = mx + (int)(fix2float15(f.game.skier_x) * half);
    tri(rx, ry - 7, rx - 5, ry + 5, rx + 5, ry + 5, RED);            // you are here
}

static void draw_hud(void) {
    clip_from(0);
    const game_view_t *g = &f.game;
    char line[64];

    // top centre: time and score
    snprintf(line, sizeof line, "%lu:%04.1f", (unsigned long)(g->run_ms / 60000),
             (double)((g->run_ms % 60000) / 1000.0f));
    round_rect(258, 10, 124, 30, 14, CARD);
    text(320 - (int)strlen(line) * 4, 17, line, INK, CARD);
    snprintf(line, sizeof line, "%ld", (long)g->score);
    round_rect(282, 46, 76, 40, 18, CARD);
    big_text(320 - (int)strlen(line) * 8, 50, line, INK, CARD);

    // under the score: gate result, or the gate count
    bool ev = g->state == GS_RUN && g->last_event && g->run_ms - g->last_event_ms < 1200 &&
              (g->last_event == GAME_EV_GATE || g->last_event == GAME_EV_MISS ||
               g->last_event == GAME_EV_CRASH);
    if (ev) {
        bool ok = g->last_event == GAME_EV_GATE;
        snprintf(line, sizeof line, ok ? "+10  NICE GATE!" :
                 (g->last_event == GAME_EV_CRASH ? "OUCH! CRASHED  -10" : "MISSED  -5"));
        int w = (int)strlen(line) * 8 + 32;
        round_rect(320 - w / 2, 92, w, 28, 13, ok ? GREEN : RED);
        text(320 - (int)strlen(line) * 4, 98, line, ok ? INK : WHITE, ok ? GREEN : RED);
    } else if (g->state == GS_RUN) {
        snprintf(line, sizeof line, "GATE %u / %u", g->gates_passed + g->gates_missed, SKI_RUN_GATES);
        int w = (int)strlen(line) * 8 + 32;
        round_rect(320 - w / 2, 92, w, 28, 13, CARD);
        text(320 - (int)strlen(line) * 4, 98, line, INK, CARD);
    }

    // top left: link status
    bool live = f.live && !f.keyboard;
    const char *st = f.weave ? "AUTO-WEAVE" : (live ? "BOARD LIVE" :
                     (f.ever ? (f.live ? "KEYS" : "BOARD LOST") : "NO BOARD"));
    int w = (int)strlen(st) * 8 + 40;
    round_rect(12, 12, w, 28, 13, CARD);
    disc(30, 25, 5, live ? MED_GREEN : RED);
    text(42, 18, st, INK, CARD);

    // bottom left: speed card with the steering meter
    round_rect(12, 398, 132, 70, 14, CARD);
    snprintf(line, sizeof line, "%d", (int)(fix2float15(g->speed) * 3.6f));
    big_text(26, 406, line, INK, CARD);
    text(26 + (int)strlen(line) * 16 + 4, 420, "km/h", INK, CARD);
    int bx = 24, bw = 108, byy = 446;
    rect(bx, byy, bw, 8, MIX(WHITE, BLUE, 2));
    rect(bx + bw / 2, byy - 2, 2, 12, INK);
    int nx = bx + bw / 2 + (int)(fix2float15(g->steer) * (bw / 2 - 4));
    disc(nx, byy + 4, 6, ORANGE);

    // top right: trail map
    draw_map();
}

static void draw_overlay(void) {
    clip_from(0);
    const game_view_t *g = &f.game;
    char line[64];
    if (g->state == GS_MENU) {
        round_rect(164, 150, 312, 140, 20, CARD);
        big_text(272, 162, "SKISIM", INK, CARD);
        text(224, 202, "Stand level on the board", INK, CARD);
        text(184, 222, "Ride through the gates, dodge rocks", INK, CARD);
        text(208, 244, "Lean RIGHT and hold to start", RED, CARD);
        text(192, 264, "(or type g in the serial monitor)", BLUE, CARD);
    } else if (g->state == GS_RESULT) {
        round_rect(150, 150, 340, 140, 20, CARD);
        big_text(224, 162, "RUN COMPLETE", INK, CARD);
        snprintf(line, sizeof line, "Score %ld    Best %ld", (long)g->score, (long)g->best);
        text(320 - (int)strlen(line) * 4, 206, line, INK, CARD);
        snprintf(line, sizeof line, "Gates %u of %u", g->gates_passed, SKI_RUN_GATES);
        text(320 - (int)strlen(line) * 4, 228, line, INK, CARD);
        int left = SKI_RESULT_SECONDS - (int)(g->state_ms / 1000);
        if (left < 0) left = 0;
        snprintf(line, sizeof line, "Back to the start in %d s", left);
        text(320 - (int)strlen(line) * 4, 256, line, BLUE, CARD);
    }
}

// ---------------------------------------------------------------------------
// Frame loop
//
// The driver shows one buffer while we draw the other, and swaps them every
// second video frame (30 fps). It sets start_flag when a fresh back buffer is
// ready; we then have about 33 ms to draw the whole picture into it (a frame
// takes 12-15 ms). The [render] log line reports the actual times.
// ---------------------------------------------------------------------------
static void render_one_frame(uint32_t frame) {
    take_snapshot();
    const game_view_t *g = &f.game;
    float lean_f = fix2float15(g->steer);
    float skid = fabsf(sinf((fix2float15(g->heading) - fix2float15(g->course)) * 0.0174533f));
    bool spray = g->state == GS_RUN && fix2float15(g->speed) > 4.0f &&
                 (fabsf(lean_f) > 0.45f || skid > 0.25f);    // hard carve or a skid

    static int last_state = -1;
    if ((int)g->state != last_state) {
        if (g->state == GS_RUN) { trail_reset(); carve_n = 0; }
        last_state = (int)g->state;
    }
    camera_update();
    carve_update();
    trail_update();

    draw_sky();
    draw_scenery();
    draw_snow();
    draw_objects(frame);
    clip_from(0);
    draw_rider(rider_x(), lean_f, fix2float15(g->heading), spray, frame);
    draw_snowfall(frame);
    draw_hud();
    draw_overlay();
}

static void wait_for_back_buffer(void) {
    volatile int *flag = &start_flag;
    while (*flag == 0) tight_loop_contents();
    *flag = 0;
}

void render_core1_entry(void) {
    audio_init_core1();          // the audio interrupt lives on this core

    uint32_t frame = 0, n = 0, sum_us = 0, max_us = 0;
    absolute_time_t next_stat = make_timeout_time_ms(5000);
    while (true) {
        wait_for_back_buffer();
        fb = (uint8_t *)current_draw_buffer;
        absolute_time_t t0 = get_absolute_time();
        render_one_frame(frame++);
        uint32_t us = (uint32_t)absolute_time_diff_us(t0, get_absolute_time());
        sum_us += us; n++;
        if (us > max_us) max_us = us;
        if (absolute_time_diff_us(get_absolute_time(), next_stat) <= 0) {
            printf("[render] %lu frames in 5 s, draw avg %lu.%lu ms, max %lu.%lu ms\n",
                   (unsigned long)n, (unsigned long)(sum_us / n / 1000),
                   (unsigned long)(sum_us / n / 100 % 10),
                   (unsigned long)(max_us / 1000), (unsigned long)(max_us / 100 % 10));
            n = sum_us = max_us = 0;
            next_stat = make_timeout_time_ms(5000);
        }
    }
}
