// VGA drawing on core 1: the game screen, seen from behind the rider.
//
// The scene: a steep groomed run between snowy hills, dropping away over a
// crest below the mountains. The camera is fixed on the run, so the run, the
// hills, the sky and the mountains are drawn once and never move. Only the
// objects on the run (sign gates, trees, edge poles, snow marks) and the
// snowboarder move.
//
// Perspective: an object z metres ahead gets
//     s  = 1 / (z / Z_SCALE + 1)                    (1 at the rider, small far away)
//     sy = HORIZON + (GROUND_Y - HORIZON) * s       (screen row of its base)
//     hw = HW_TOP + (HW_BOT - HW_TOP) * s           (half-width of the run on that row)
//     sx = CX + x * hw                              (x = -1 left edge .. +1 right edge)
// so objects come over the crest small and grow as they rush towards you,
// always lined up with the edges of the run. The rider moves across the run
// the same way at z = 0, which keeps what you see and what is scored identical.
//
// The course VGA driver is single-buffered here (DOUBLE_BUFFER_NONE). Each
// frame we repaint the background only where something was last frame
// (bg_span() recomputes the background for any row), then draw again.
// The course fill routines do not clip negative coordinates, so all drawing
// goes through the clipped helpers below.

#include "render.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/sync.h"

#include "vga16_graphics_v3.h"
#include "audio.h"
#include "config.h"

#define FRAME_MS     16          // up to 60 frames per second (frames that run long just start the next one)

// Screen layout
#define SCR_W        640
#define SCR_H        480
#define HUD_H        40          // status bar at the top
#define HORIZON      170         // crest of the run / foot of the mountains
#define GROUND_Y     446         // screen row of the rider's board
#define CX           320
#define HW_TOP       46.0f       // half-width of the run at the crest
#define HW_BOT       285.0f      // half-width of the run at the rider
#define Z_SCALE      5.0f        // metres per perspective step

#define SKY          LIGHT_BLUE
#define RUN_SNOW     WHITE       // groomed run
#define SIDE_SNOW    LIGHT_BLUE  // shaded snow on the hills beside the run
#define GROOM        LIGHT_BLUE  // corduroy lines on the run
#define HUD_BG       DARK_BLUE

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
// Clipped drawing helpers, with bounding-box tracking
// ---------------------------------------------------------------------------
typedef struct { short x0, y0, x1, y1; } box_t;   // inclusive; x1 < x0 means empty

// Clip window: drawing outside it is skipped. In "dry" mode nothing is drawn
// at all, only the bounding box is measured.
static int   clip_x0 = 0, clip_y0 = 0, clip_x1 = SCR_W - 1, clip_y1 = SCR_H - 1;
static bool  dry = false;
static box_t cur_box;               // grows as one thing is drawn

// Strip buffer: changed areas are composed here (one byte per pixel) and then
// copied to the screen in one pass, so the monitor never sees a half-drawn
// picture. STRIP rows x full width = 10 KB of RAM.
#define STRIP 16
static uint8_t sbuf[STRIP][SCR_W];
static bool    to_buf = false;
static int     sb_y0;                    // screen row of sbuf[0]

static inline void put_span(int y, int xa, int xb, char c) {   // xa..xb inclusive, already clipped
    if (to_buf) memset(&sbuf[y - sb_y0][xa], c, (size_t)(xb - xa + 1));
    else        drawHLine(xa, y, xb - xa + 1, c);
}

static inline void put_px(int x, int y, char c) {
    if (to_buf) sbuf[y - sb_y0][x] = (uint8_t)c;
    else        drawPixel((short)x, (short)y, c);
}

// Copy columns x0..x1 of rows y0..y1 from the strip buffer to the screen.
// The driver packs two pixels per byte (even x = low nibble, odd x = high);
// each byte is written once, with its final value.
extern char *current_draw_buffer;
static void flush_strip(int x0, int y0, int x1, int y1) {
    for (int y = y0; y <= y1; y++) {
        const uint8_t *src = sbuf[y - sb_y0];
        uint8_t *row = (uint8_t *)current_draw_buffer + 320 * y;
        int x = x0;
        if (x & 1) { row[x >> 1] = (uint8_t)((row[x >> 1] & 0x0F) | (src[x] << 4)); x++; }
        for (; x + 1 <= x1; x += 2) row[x >> 1] = (uint8_t)(src[x] | (src[x + 1] << 4));
        if (x == x1) row[x >> 1] = (uint8_t)((row[x >> 1] & 0xF0) | src[x]);
    }
}

static void set_clip(int x0, int y0, int x1, int y1) {
    clip_x0 = x0 < 0 ? 0 : x0;
    clip_y0 = y0 < 0 ? 0 : y0;
    clip_x1 = x1 > SCR_W - 1 ? SCR_W - 1 : x1;
    clip_y1 = y1 > SCR_H - 1 ? SCR_H - 1 : y1;
}
static void clip_from(int y0) { set_clip(0, y0, SCR_W - 1, SCR_H - 1); }

static void box_begin(void) { cur_box.x0 = SCR_W; cur_box.y0 = SCR_H; cur_box.x1 = -1; cur_box.y1 = -1; }

static void box_add(int x0, int y0, int x1, int y1) {
    if (x0 < cur_box.x0) cur_box.x0 = (short)x0;
    if (y0 < cur_box.y0) cur_box.y0 = (short)y0;
    if (x1 > cur_box.x1) cur_box.x1 = (short)x1;
    if (y1 > cur_box.y1) cur_box.y1 = (short)y1;
}

static void hspan(int y, int xa, int xb, char c) {
    if (y < clip_y0 || y > clip_y1) return;
    if (xa > xb) { int t = xa; xa = xb; xb = t; }
    if (xa < clip_x0) xa = clip_x0;
    if (xb > clip_x1) xb = clip_x1;
    if (xb < xa) return;
    if (!dry) put_span(y, xa, xb, c);
    box_add(xa, y, xb, y);
}

static void rect(int x, int y, int w, int h, char c) {
    int j0 = y < clip_y0 ? clip_y0 : y, j1 = y + h - 1 > clip_y1 ? clip_y1 : y + h - 1;
    for (int j = j0; j <= j1; j++) hspan(j, x, x + w - 1, c);
}

static void disc(int cx, int cy, int r, char c) {
    int d0 = clip_y0 - cy > -r ? clip_y0 - cy : -r, d1 = clip_y1 - cy < r ? clip_y1 - cy : r;
    for (int dy = d0; dy <= d1; dy++) {
        int q = r * r - dy * dy, dx = 0;
        while ((dx + 1) * (dx + 1) <= q) dx++;           // integer sqrt, r is small
        hspan(cy + dy, cx - dx, cx + dx, c);
    }
}

static void tri(float x0, float y0, float x1, float y1, float x2, float y2, char c) {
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
        hspan(y, xa >> 16, xb >> 16, c);
    }
}

// Four-corner shape (two triangles)
static void quad(float ax, float ay, float bx, float by, float cx, float cy,
                 float dx, float dy, char c) {
    tri(ax, ay, bx, by, cx, cy, c);
    tri(ax, ay, cx, cy, dx, dy, c);
}

// Thick line as a quad, any direction
static void thick(float x0, float y0, float x1, float y1, float w, char c) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) { disc((int)x0, (int)y0, (int)(w / 2), c); return; }
    float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
    quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

static void text(int x, int y, const char *s, char fg, char bg) {
    drawTextVGA437((short)(x & ~1), (short)y, (char *)s, fg, bg);   // 8x16 font
}

// ---------------------------------------------------------------------------
// Background: sky and mountains (drawn once), the run and the hills (bg_span
// can repaint any piece of them at any time)
// ---------------------------------------------------------------------------
static float half_width_at(int y) {
    float s = (float)(y - HORIZON) / (float)(GROUND_Y - HORIZON);
    return HW_TOP + (HW_BOT - HW_TOP) * s;
}

// Corduroy lines across the run (fractions of the half-width)
static const float GROOM_U[] = { -0.66f, -0.33f, 0.0f, 0.33f, 0.66f };

// Repaint the background on row y from xa to xb (both inclusive)
// Per-row edges of the run and corduroy positions, worked out once
#define N_GROOM (sizeof GROOM_U / sizeof GROOM_U[0])
static short row_xl[SCR_H], row_xr[SCR_H], row_groom[SCR_H][N_GROOM];
static bool  rows_ready = false;

static void build_row_tables(void) {
    for (int y = HORIZON + 1; y < SCR_H; y++) {
        float hw = half_width_at(y);
        row_xl[y] = (short)(CX - hw);
        row_xr[y] = (short)(CX + hw);
        for (unsigned i = 0; i < N_GROOM; i++) row_groom[y][i] = (short)(CX + GROOM_U[i] * hw);
    }
    rows_ready = true;
}

static void bg_span(int y, int xa, int xb) {
    if (y <= HORIZON || y >= SCR_H) return;
    if (xa < 0) xa = 0;
    if (xb > SCR_W - 1) xb = SCR_W - 1;
    if (xb < xa) return;
    if (!rows_ready) build_row_tables();
    int xl = row_xl[y], xr = row_xr[y];

    // hills | run | hills
    if (xa < xl) put_span(y, xa, xb < xl ? xb : xl - 1, SIDE_SNOW);
    int ra = xa > xl ? xa : xl, rb = xb < xr ? xb : xr;
    if (rb >= ra) put_span(y, ra, rb, RUN_SNOW);
    if (xb > xr) put_span(y, xa > xr ? xa : xr + 1, xb, SIDE_SNOW);

    // crisp edges of the run, and corduroy on alternate rows
    if (xl >= xa && xl <= xb) put_px(xl, y, BLUE);
    if (xr >= xa && xr <= xb) put_px(xr, y, BLUE);
    if (y & 1) {
        for (unsigned i = 0; i < N_GROOM; i++) {
            int gx = row_groom[y][i];
            if (gx >= xa && gx <= xb) put_px(gx, y, GROOM);
        }
    }
}

static void draw_background(void) {
    clip_from(0);
    box_begin();
    rect(0, 0, SCR_W, HUD_H, HUD_BG);
    rect(0, HUD_H, SCR_W, HORIZON - HUD_H + 1, SKY);

    // far mountain range: (peak x, peak y, half width, colour)
    static const short peaks[][4] = {
        {  40, 104, 150, BLUE }, { 205, 84, 170, DARK_BLUE }, { 380, 110, 140, BLUE },
        { 520,  88, 165, DARK_BLUE }, { 660, 112, 130, BLUE },
    };
    for (unsigned i = 0; i < sizeof peaks / sizeof peaks[0]; i++) {
        float px = peaks[i][0], py = peaks[i][1], hw = peaks[i][2];
        tri(px, py, px - hw, HORIZON, px + hw, HORIZON, (char)peaks[i][3]);
        float k = 0.30f;                                         // snow cap
        tri(px, py, px - hw * k, py + (HORIZON - py) * k, px + hw * k, py + (HORIZON - py) * k, WHITE);
    }
    for (int y = HORIZON + 1; y < SCR_H; y++) bg_span(y, 0, SCR_W - 1);
}

// ---------------------------------------------------------------------------
// Objects on the run
// ---------------------------------------------------------------------------
static bool project(fix15 xw, fix15 zw, float *sx, float *sy, float *k) {
    float z = fix2float15(zw);
    if (z < -0.9f) return false;
    float s = 1.0f / (z / Z_SCALE + 1.0f);
    *sy = HORIZON + (GROUND_Y - HORIZON) * s;
    float hw = HW_TOP + (HW_BOT - HW_TOP) * s;
    *sx = CX + fix2float15(xw) * hw;
    *k = hw / HW_BOT;                 // size factor: 1 at the rider
    return *sy < SCR_H + 60;
}

static float maxf(float a, float b) { return a > b ? a : b; }

// Round sign on a black pole, white arrow pointing dir (-1 left, +1 right)
static void sign_post(float sx, float sy, float k, char face, int dir) {
    float ph = 120 * k, pw = maxf(2, 6 * k), r = maxf(3, 22 * k);
    rect((int)(sx - pw / 2), (int)(sy - ph), (int)pw, (int)ph, BLACK);
    float cy = sy - ph - r * 0.6f;
    disc((int)sx, (int)cy, (int)r + 1, BLACK);                    // rim
    disc((int)sx, (int)cy, (int)r, face);
    if (r >= 6) {                                                  // arrow
        float L = r * 0.62f, t = r * 0.20f, hd = r * 0.40f;
        rect((int)(sx - L * 0.5f), (int)(cy - t), (int)(L * 0.75f), (int)maxf(1, 2 * t), WHITE);
        if (dir > 0) tri(sx + L * 0.2f, cy - hd, sx + L * 0.2f, cy + hd, sx + L * 0.75f, cy, WHITE);
        else         tri(sx - L * 0.2f, cy - hd, sx - L * 0.2f, cy + hd, sx - L * 0.75f, cy, WHITE);
        if (dir < 0) rect((int)(sx - L * 0.25f), (int)(cy - t), (int)(L * 0.75f), (int)maxf(1, 2 * t), WHITE);
    }
}

static void draw_obj(const game_obj_t *o) {
    float sx, sy, k;
    switch (o->kind) {
    case OBJ_DOT:                      // snow mark streaming past
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        rect((int)sx, (int)sy, (int)maxf(1, 10 * k), (int)maxf(1, 2 * k), LIGHT_BLUE);
        break;

    case OBJ_POLE: {                   // orange marker on the edge of the run
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        int h = (int)maxf(2, 46 * k), w = (int)maxf(1, 5 * k);
        rect((int)sx - w / 2, (int)sy - h, w, h, ORANGE);
        rect((int)sx - w / 2, (int)sy - h, w, (int)maxf(1, h / 4), RED);
        break;
    }

    case OBJ_TREE: {
        if (!project(o->x, o->z, &sx, &sy, &k)) return;
        float th = maxf(1, 18 * k), tw = maxf(2, 10 * k);
        float H = 130 * k, W = 70 * k;
        rect((int)(sx - tw / 2), (int)(sy - th), (int)tw, (int)th, DARK_ORANGE);
        char leaf = o->variant ? MED_GREEN : DARK_GREEN;
        tri(sx - W / 2, sy - th, sx + W / 2, sy - th, sx, sy - th - H * 0.75f, leaf);
        tri(sx - W * 0.38f, sy - th - H * 0.35f, sx + W * 0.38f, sy - th - H * 0.35f,
            sx, sy - th - H, leaf);
        if (k > 0.35f) {               // snow on the branches
            tri(sx - W * 0.12f, sy - th - H * 0.82f, sx + W * 0.12f, sy - th - H * 0.82f,
                sx, sy - th - H, WHITE);
        }
        break;
    }

    case OBJ_GATE: {                   // pass between the two signs
        char face = o->variant ? GREEN : BLUE;
        float lx, ly, lk, rx, ry, rk;
        if (!project(o->x - o->half_w, o->z, &lx, &ly, &lk)) return;
        if (!project(o->x + o->half_w, o->z, &rx, &ry, &rk)) return;
        sign_post(lx, ly, lk, face, +1);     // left sign points right, into the gate
        sign_post(rx, ry, rk, face, -1);     // right sign points left
        break;
    }
    }
}

// ---------------------------------------------------------------------------
// The snowboarder, seen from behind
// ---------------------------------------------------------------------------
static int rider_x(void) {
    return CX + (int)(fix2float15(f.game.skier_x) * HW_BOT);
}

// Carve line: where the board has been over the last metre or so. The rider
// stands at z = 0 near the bottom of the screen, so the groove runs from the
// board towards the camera (z < 0) and off the bottom edge.
#define CARVE_N 40
static float carve_d[CARVE_N], carve_x[CARVE_N];
static int   carve_n;

static void carve_reset(void) { carve_n = 0; }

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

// screen point for a spot on the slope just behind the rider (z <= 0)
static void slope_point(float x, float z, float *sx, float *sy) {
    float sc = 1.0f / (z / 5.0f + 1.0f);
    *sy = HORIZON + (GROUND_Y - HORIZON) * sc;
    *sx = CX + x * (HW_TOP + (HW_BOT - HW_TOP) * sc);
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
        thick(px, py, qx, qy, 5, LIGHT_BLUE);
        px = qx; py = qy;
        if (py > SCR_H) break;
    }
}

static void ellipse(int cx, int cy, int rx, int ry, char c) {
    for (int dy = -ry; dy <= ry; dy++) {
        float t = 1.0f - (float)(dy * dy) / (float)(ry * ry);
        int dx = (int)(rx * sqrtf(t > 0 ? t : 0));
        hspan(cy + dy, cx - dx, cx + dx, c);
    }
}

static void draw_rider(int bx, float lean, float heading_deg, bool spray, uint32_t frame) {
    // lean: -1 (heel edge) .. +1 (toe edge). The body tips into the turn.
    // heading: board direction (0 = pointing down the hill, away from the
    // camera; +-90 = across the slope). Seen from behind and above, a board
    // pointing downhill looks short and upright, one across the slope looks
    // long and flat.
    float L = lean * 26.0f;
    float by = GROUND_Y;
    float hr = heading_deg * 0.0174533f;
    float ux = sinf(hr), uy = -cosf(hr) * 0.40f;     // board direction on screen

    // groove in the snow, then a soft shadow, both under the board
    if (f.game.state == GS_RUN) draw_carve();
    ellipse(bx + 12, (int)by + 6, (int)(fabsf(ux) * 58.0f) + 22, 8, LIGHT_BLUE);

    // snow spray thrown off the edge in hard, fast turns
    if (spray) {
        int side = lean > 0 ? -1 : 1;
        for (int i = 0; i < 18; i++) {
            uint32_t h = (frame * 2654435761u) ^ (uint32_t)(i * 40503u);
            int px = bx + side * (30 + (int)(h % 46u));
            int py = (int)by - 6 - (int)((h >> 8) % 34u);
            rect(px, py, 3, 2, i & 1 ? WHITE : LIGHT_BLUE);
        }
    }

    // board: dark plank with a red top sheet, along the heading
    float hl = 64.0f;
    thick(bx - hl * ux, by - hl * uy, bx + hl * ux, by + hl * uy, 14, BLACK);
    thick(bx - hl * ux * 0.8f, by - hl * uy * 0.8f - 3, bx + hl * ux * 0.8f, by + hl * uy * 0.8f - 3,
          3, RED);
    disc((int)(bx + hl * ux), (int)(by + hl * uy - 2), 4, YELLOW);   // nose marker

    // feet sit on the board's bindings, stance across the board
    float fl = 22.0f;
    float lfx = bx - fl * ux - 6, lfy = by - fl * uy - 6;
    float rfx = bx + fl * ux + 6, rfy = by + fl * uy - 6;
    if (ux < 0) { float t = lfx; lfx = rfx; rfx = t; t = lfy; lfy = rfy; rfy = t; }
    if (rfx - lfx < 16) { float m = (lfx + rfx) * 0.5f; lfx = m - 8; rfx = m + 8; }

    // legs (dark trousers), knees bent
    float hipx = bx + L * 0.5f, hipy = by - 66;
    float lkx = (lfx + hipx - 11) * 0.5f - 4 + L * 0.3f, lky = (lfy + hipy) * 0.5f;
    float rkx = (rfx + hipx + 11) * 0.5f + 4 + L * 0.3f, rky = (rfy + hipy) * 0.5f;
    thick(lfx, lfy, lkx, lky, 15, DARK_BLUE);                              // shins
    thick(rfx, rfy, rkx, rky, 15, DARK_BLUE);
    thick(lkx, lky, hipx - 11, hipy, 17, DARK_BLUE);                       // thighs
    thick(rkx, rky, hipx + 11, hipy, 17, DARK_BLUE);
    disc((int)lfx, (int)lfy + 2, 6, BLACK);                                // boots
    disc((int)rfx, (int)rfy + 2, 6, BLACK);

    // jacket
    float shx = bx + L, shy = by - 122;
    quad(hipx - 22, hipy + 4, hipx + 22, hipy + 4, shx + 28, shy, shx - 28, shy, ORANGE);
    thick(shx - 6, shy + 10, hipx - 6, hipy - 6, 5, WHITE);               // logo stripe
    thick(shx + 2, shy + 14, hipx + 4, hipy - 2, 3, DARK_ORANGE);

    // arms out for balance, black gloves
    thick(shx - 24, shy + 6, shx - 52 + L * 0.2f, shy + 40 - L * 0.6f, 11, ORANGE);
    thick(shx + 24, shy + 6, shx + 52 + L * 0.2f, shy + 40 + L * 0.6f, 11, ORANGE);
    disc((int)(shx - 54 + L * 0.2f), (int)(shy + 42 - L * 0.6f), 6, BLACK);
    disc((int)(shx + 54 + L * 0.2f), (int)(shy + 42 + L * 0.6f), 6, BLACK);

    // helmet with a dark band
    float hx = shx + L * 0.25f, hy = shy - 18;
    disc((int)hx, (int)hy + 4, 9, BLACK);                                 // neck
    disc((int)hx, (int)hy - 6, 19, YELLOW);
    rect((int)hx - 18, (int)hy - 2, 36, 5, DARK_ORANGE);
}

// ---------------------------------------------------------------------------
// HUD and messages
// ---------------------------------------------------------------------------
static void draw_hud(void) {
    clip_from(0);
    const game_view_t *g = &f.game;
    char line[96];
    snprintf(line, sizeof line,
             "SCORE %4ld  BEST %4ld  GATES %2u/%-2u  MISSED %2u  %3d km/h  %5.1f s   ",
             (long)g->score, (long)g->best, g->gates_passed, SKI_RUN_GATES,
             g->gates_missed, (int)(fix2float15(g->speed) * 3.6f),
             (double)(g->run_ms / 1000.0f));
    text(8, 4, line, WHITE, HUD_BG);

    float tilt = fix2float15(f.angle) - fix2float15(f.zero);
    if (f.keyboard || !f.live) {
        snprintf(line, sizeof line, "%-26s", f.weave ? "STEER: AUTO-WEAVE" :
                 (f.ever ? (f.live ? "STEER: KEYS (k = board)" : "BOARD LOST - KEYS")
                         : "NO BOARD - KEYS a/d/w"));
    } else {
        snprintf(line, sizeof line, "BOARD LIVE  tilt %+5.1f   ", (double)tilt);
    }
    text(8, 22, line, f.live && !f.keyboard ? GREEN : YELLOW, HUD_BG);

    char msg[32];
    char col = WHITE;
    if (g->state == GS_RUN && g->last_event && g->run_ms - g->last_event_ms < 700 &&
        (g->last_event == GAME_EV_GATE || g->last_event == GAME_EV_MISS)) {
        if (g->last_event == GAME_EV_GATE) { snprintf(msg, sizeof msg, "%-20s", "+10 GATE!"); col = GREEN; }
        else                               { snprintf(msg, sizeof msg, "%-20s", "MISSED!");   col = RED; }
    } else {
        int hd = (int)lroundf(fix2float15(g->heading));
        float e = fix2float15(g->edge);
        const char *edge = e > 0.15f ? "TOE " : (e < -0.15f ? "HEEL" : "FLAT");
        const char *dir = hd > 2 ? "R" : (hd < -2 ? "L" : " ");
        snprintf(msg, sizeof msg, "BOARD %3d%s  %s     ", hd < 0 ? -hd : hd, dir, edge);
    }
    text(264, 22, msg, col, HUD_BG);

    // steer bar: only the marker moves, so only it is repainted
    static int last_nx = -1;
    int bx = 470, bw = 160, by = 24;
    int nx = bx + bw / 2 + (int)(fix2float15(g->steer) * (bw / 2 - 3));
    if (nx != last_nx) {                       // compose the bar off screen, then show it
        to_buf = true;
        sb_y0 = by - 2;
        set_clip(bx, by - 2, bx + bw - 1, by + 11);
        rect(bx, by - 2, bw, 14, HUD_BG);
        rect(bx, by, bw, 10, BLACK);
        rect(bx + bw / 2, by - 2, 1, 14, WHITE);
        rect(nx - 2, by, 5, 10, YELLOW);
        to_buf = false;
        flush_strip(bx, by - 2, bx + bw - 1, by + 11);
        clip_from(0);
        last_nx = nx;
    }
}

// Top-down trail map in the sky: the run seen from above, with the path of
// the last 40 or so metres, so the S-turns show up clearly.
#define MAP_X     526
#define MAP_Y     48
#define MAP_W     104
#define MAP_H     112
#define TRAIL_N   56            // samples, one every TRAIL_STEP metres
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
    rect(MAP_X - 2, MAP_Y - 2, MAP_W + 4, MAP_H + 4, DARK_BLUE);
    rect(MAP_X, MAP_Y, MAP_W, MAP_H, WHITE);
    int mx = MAP_X + MAP_W / 2, half = MAP_W / 2 - 6;
    rect(MAP_X + 5, MAP_Y, 1, MAP_H, BLUE);                // run edges
    rect(MAP_X + MAP_W - 6, MAP_Y, 1, MAP_H, BLUE);
    int ry = MAP_Y + MAP_H - 14;                           // rider row (downhill = down)
    for (int i = 1; i < trail_n; i++) {
        int y0 = ry - (i - 1) * 2, y1 = ry - i * 2;
        if (y1 < MAP_Y) break;
        int x0 = mx + (int)(trail[i - 1] * half), x1 = mx + (int)(trail[i] * half);
        thick((float)x0, (float)y0, (float)x1, (float)y1, 2, BLUE);
    }
    int rx = mx + (int)(fix2float15(f.game.skier_x) * half);
    float hr = fix2float15(f.game.heading) * 0.0174533f;
    float dx = sinf(hr) * 9.0f, dy = cosf(hr) * 9.0f;     // board, nose = yellow
    thick(rx - dx, ry - dy, rx + dx, ry + dy, 4, BLACK);
    disc((int)(rx + dx), (int)(ry + dy), 2, ORANGE);
}

static void draw_overlay(void) {
    clip_from(0);
    const game_view_t *g = &f.game;
    char line[64];
    if (g->state == GS_MENU) {
        drawTextGrotesk32(272, 196, "SKISIM", DARK_BLUE, RUN_SNOW);
        text(224, 238, "Stand level on the board", DARK_BLUE, RUN_SNOW);
        text(208, 258, "Lean RIGHT and hold to start", DARK_BLUE, RUN_SNOW);
        text(192, 278, "(or type g in the serial monitor)", BLUE, RUN_SNOW);
    } else if (g->state == GS_RESULT) {
        drawTextGrotesk32(224, 196, "RUN COMPLETE", DARK_BLUE, RUN_SNOW);
        snprintf(line, sizeof line, "  Score %ld    Best %ld  ", (long)g->score, (long)g->best);
        text(320 - (int)strlen(line) * 4, 238, line, DARK_BLUE, RUN_SNOW);
        snprintf(line, sizeof line, "  Gates %u of %u  ", g->gates_passed, SKI_RUN_GATES);
        text(320 - (int)strlen(line) * 4, 258, line, DARK_BLUE, RUN_SNOW);
        int left = SKI_RESULT_SECONDS - (int)(g->state_ms / 1000);
        if (left < 0) left = 0;
        snprintf(line, sizeof line, "  Back to the start in %d s  ", left);
        text(320 - (int)strlen(line) * 4, 278, line, BLUE, RUN_SNOW);
    }
}

// ---------------------------------------------------------------------------
// Frame loop
//
// The driver has one frame buffer, so anything erased and then redrawn can be
// caught half-done by the monitor, which shows up as blinking. To avoid that:
//  1. only things that changed since the last frame are touched at all, and
//  2. each changed area is rebuilt in strips of STRIP rows: background, then
//     every object far to near, then the rider, all clipped to that strip.
//     A row is blank for a few microseconds at most, not most of a frame.
// ---------------------------------------------------------------------------
#define MAX_DIRTY (2 * GAME_MAX_OBJ + 4)

typedef struct { uint8_t kind, variant; fix15 x, z; box_t box; } drawn_t;   // x, z exact: any move redraws

static drawn_t prev_d[GAME_MAX_OBJ], cur_d[GAME_MAX_OBJ];
static uint8_t cur_order[GAME_MAX_OBJ];
static int     n_prev, n_cur;
static box_t   dirty[MAX_DIRTY];
static int     n_dirty;
static box_t   rider_box;

static bool box_empty(const box_t *b) { return b->x1 < b->x0; }

static bool box_hit(const box_t *a, const box_t *b) {
    return !box_empty(a) && !box_empty(b) &&
           a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1;
}

static void add_dirty(const box_t *b) {
    if (box_empty(b)) return;
    box_t m = *b;
    // fold in every dirty box it touches, so no area is rebuilt twice
    for (int i = 0; i < n_dirty; ) {
        box_t e = { (short)(dirty[i].x0 - 1), (short)(dirty[i].y0 - 1),
                    (short)(dirty[i].x1 + 1), (short)(dirty[i].y1 + 1) };
        if (box_hit(&m, &e)) {
            if (dirty[i].x0 < m.x0) m.x0 = dirty[i].x0;
            if (dirty[i].y0 < m.y0) m.y0 = dirty[i].y0;
            if (dirty[i].x1 > m.x1) m.x1 = dirty[i].x1;
            if (dirty[i].y1 > m.y1) m.y1 = dirty[i].y1;
            dirty[i] = dirty[--n_dirty];
            i = 0;
        } else {
            i++;
        }
    }
    if (n_dirty < MAX_DIRTY) dirty[n_dirty++] = m;
}

// Sort objects far to near and measure where each one lands on screen
static void measure_objects(void) {
    int n = f.game.n_obj;
    for (int i = 0; i < n; i++) cur_order[i] = (uint8_t)i;
    for (int i = 1; i < n; i++) {               // insertion sort by z, far first
        uint8_t k = cur_order[i];
        int j = i - 1;
        while (j >= 0 && f.game.obj[cur_order[j]].z < f.game.obj[k].z) {
            cur_order[j + 1] = cur_order[j]; j--;
        }
        cur_order[j + 1] = k;
    }
    dry = true;
    clip_from(HORIZON + 1);
    for (int i = 0; i < n; i++) {
        const game_obj_t *o = &f.game.obj[cur_order[i]];
        drawn_t *d = &cur_d[i];
        float sx = 0, sy = 0, k = 0;
        bool vis = project(o->x, o->z, &sx, &sy, &k);
        d->kind = o->kind; d->variant = o->variant;
        d->x = o->x; d->z = o->z;
        box_begin();
        if (vis) draw_obj(o);
        d->box = cur_box;
    }
    dry = false;
    n_cur = n;
}

// Mark what changed: objects that moved, appeared or left
static void diff_objects(void) {
    bool used[GAME_MAX_OBJ] = { false };
    for (int i = 0; i < n_cur; i++) {
        drawn_t *c = &cur_d[i];
        bool same = false;
        for (int j = 0; j < n_prev && !same; j++) {
            drawn_t *p = &prev_d[j];
            if (!used[j] && p->kind == c->kind && p->variant == c->variant &&
                p->x == c->x && p->z == c->z) {
                used[j] = true; same = true;
            }
        }
        if (!same) add_dirty(&c->box);
    }
    for (int j = 0; j < n_prev; j++) if (!used[j]) add_dirty(&prev_d[j].box);
}

static void rebuild(const box_t *b, int rx, float lean, float head, bool spray, uint32_t frame) {
    for (int y = b->y0; y <= b->y1; y += STRIP) {
        int ye = y + STRIP - 1 > b->y1 ? b->y1 : y + STRIP - 1;
        box_t strip = { b->x0, (short)y, b->x1, (short)ye };
        to_buf = true;                       // compose off screen ...
        sb_y0 = y;
        for (int r = y; r <= ye; r++) bg_span(r, b->x0, b->x1);
        set_clip(b->x0, y, b->x1, ye);
        for (int i = 0; i < n_cur; i++) {
            if (box_hit(&cur_d[i].box, &strip)) draw_obj(&f.game.obj[cur_order[i]]);
        }
        if (box_hit(&rider_box, &strip)) draw_rider(rx, lean, head, spray, frame);
        to_buf = false;
        flush_strip(b->x0, y, b->x1, ye);    // ... then show it in one pass
    }
}

// Trail map: rebuilt in strips too, and only when something on it changed
static void update_map(bool force) {
    static int last_sig = -1;
    int sig = trail_n * 7919 + (int)(trail_next * 4.0f) * 31 +
              (int)(fix2float15(f.game.skier_x) * 50.0f) * 131 +
              (int)(fix2float15(f.game.heading) / 4.0f);
    if (!force && sig == last_sig) return;
    last_sig = sig;
    for (int y = MAP_Y - 2; y < MAP_Y + MAP_H + 2; y += STRIP) {
        int ye = y + STRIP - 1 > MAP_Y + MAP_H + 1 ? MAP_Y + MAP_H + 1 : y + STRIP - 1;
        to_buf = true;
        sb_y0 = y;
        set_clip(MAP_X - 2, y, MAP_X + MAP_W + 1, ye);
        draw_map();                          // its frame covers every pixel of the box
        to_buf = false;
        flush_strip(MAP_X - 2, y, MAP_X + MAP_W + 1, ye);
    }
}

static int  last_state = -1;
static int  last_x = -10000, last_lean = 1000, last_head = 1000;
static bool last_spray = false;

static void render_one_frame(uint32_t frame) {
    take_snapshot();
    const game_view_t *g = &f.game;
    float lean_f = fix2float15(g->steer);
    int lean = (int)lroundf(lean_f * 13.0f);          // ignore sensor jitter
    float lean_q = (float)lean / 13.0f;
    int x = rider_x();
    int head = (int)lroundf(fix2float15(g->heading) / 3.0f);
    float head_q = (float)head * 3.0f;
    float skid = fabsf(sinf((fix2float15(g->heading) - fix2float15(g->course)) * 0.0174533f));
    bool spray = g->state == GS_RUN && fix2float15(g->speed) > 4.0f &&
                 (fabsf(lean_f) > 0.45f || skid > 0.25f);    // hard carve or a skid
    carve_update();
    int carve_key = (int)(fix2float15(g->dist) * 25.0f) + (int)(fix2float15(g->skier_x) * 400.0f);
    static int last_carve_key = 0;
    bool new_screen = (int)g->state != last_state;
    bool rider_moved = new_screen || x != last_x || lean != last_lean ||
                       head != last_head || spray || last_spray ||
                       (g->state == GS_RUN && carve_key != last_carve_key);
    last_carve_key = carve_key;

    n_dirty = 0;
    measure_objects();

    box_t old_rider = rider_box;
    dry = true;
    clip_from(HORIZON + 1);
    box_begin();
    draw_rider(x, lean_q, head_q, spray, frame);
    dry = false;
    rider_box = cur_box;

    if (new_screen) {
        box_t all = { 0, (short)(HORIZON + 1), (short)(SCR_W - 1), (short)(SCR_H - 1) };
        add_dirty(&all);
        if (g->state == GS_RUN) { trail_reset(); carve_reset(); }
        last_state = (int)g->state;
    } else {
        diff_objects();
        if (rider_moved) { add_dirty(&old_rider); add_dirty(&rider_box); }
    }

    box_t ov = { 0, 190, (short)(SCR_W - 1), 300 };      // menu / results text band
    bool overlay_hit = new_screen;
    for (int i = 0; i < n_dirty; i++) {
        rebuild(&dirty[i], x, lean_q, head_q, spray, frame);
        if (box_hit(&dirty[i], &ov)) overlay_hit = true;
    }

    memcpy(prev_d, cur_d, sizeof(drawn_t) * (size_t)n_cur);
    n_prev = n_cur;
    last_x = x;
    last_lean = lean;
    last_head = head;
    last_spray = spray;

    clip_from(0);
    draw_hud();
    trail_update();
    update_map(new_screen);
    static uint32_t last_overlay_s = 0xFFFFFFFF;          // results countdown ticks once a second
    uint32_t sec = g->state_ms / 1000;
    if (overlay_hit || (g->state == GS_RESULT && sec != last_overlay_s)) {
        clip_from(0);
        draw_overlay();
        last_overlay_s = sec;
    }
}

void render_core1_entry(void) {
    audio_init_core1();          // the audio interrupt lives on this core
    draw_background();

    uint32_t frame = 0;
    absolute_time_t next = get_absolute_time();
    while (true) {
        render_one_frame(frame++);
        next = delayed_by_ms(next, FRAME_MS);
        if (absolute_time_diff_us(get_absolute_time(), next) < 0) {
            next = get_absolute_time();              // frame ran long: don't try to catch up
        } else {
            sleep_until(next);
        }
    }
}
