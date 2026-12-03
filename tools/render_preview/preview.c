// Render the SkiSim server screen on a laptop, to PNG files.
//
// Builds server/src/render.c and game.c for the host, runs the real game for
// a few seconds with a scripted rider, and saves frames using the 16 colours
// the VGA hardware produces. Use it to try out drawing changes without
// flashing a Pico. See README.md in this folder.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

uint64_t preview_now_us = 0;
char *current_draw_buffer;
int start_flag;

// Text routines, same as the course VGA driver (vga16_graphics_v3.c)
#include "font_rom_237_brl4.h"
#include "font_Grotesk16x32.h"
#include "font_Arial_round_16x24.h"
#include "font_Tiny8.h"
int drawTextVGA437(short x, short y, char *str, char color, char bgcolor) {
    int n = 0;
    char *d = current_draw_buffer + ((640 * y + x) >> 1);
    if (x < 0 || y < 0 || x > 630 || y > 463) return 0;
    char pv[4] = { (char)(bgcolor << 4 | bgcolor), (char)(color << 4 | bgcolor),
                   (char)(bgcolor << 4 | color), (char)(color << 4 | color) };
    while (*str) {
        if (x + 8 > 639) return n;
        char c = *str++; n++;
        for (int i = 0; i < 16; i++) {
            unsigned char line = (unsigned char)bigFont[(int)c * 16 + i];
            d[i * 320] = pv[(line >> 6) & 3]; d[i * 320 + 1] = pv[(line >> 4) & 3];
            d[i * 320 + 2] = pv[(line >> 2) & 3]; d[i * 320 + 3] = pv[line & 3];
        }
        d += 4; x += 8;
    }
    return n;
}
int drawTextGrotesk32(short x, short y, char *str, char color, char bgcolor) {
    int n = 0;
    char *d = current_draw_buffer + ((640 * y + x) >> 1);
    if (x < 0 || y < 0 || y > 479 - 32) return 0;
    char pv[4] = { (char)(bgcolor << 4 | bgcolor), (char)(color << 4 | bgcolor),
                   (char)(bgcolor << 4 | color), (char)(color << 4 | color) };
    while (*str) {
        if (x + 16 > 639) return n;
        char c = (char)(*str++ - 32); n++;
        for (int i = 0; i < 31; i++) {
            for (int h = 0; h < 2; h++) {
                unsigned char line = (unsigned char)Grotesk16x32[(int)c * 64 + 2 * i + h];
                d[i * 320 + 4 * h]     = pv[(line >> 6) & 3]; d[i * 320 + 4 * h + 1] = pv[(line >> 4) & 3];
                d[i * 320 + 4 * h + 2] = pv[(line >> 2) & 3]; d[i * 320 + 4 * h + 3] = pv[line & 3];
            }
        }
        d += 8; x += 16;
    }
    return n;
}
void audio_init_core1(void) {}

// The renderer itself, with its static functions visible here
#include "render.c"

// The 16 colours as the resistor DAC makes them (red/blue 330 ohm, green
// 470 + 330 ohm into a 75 ohm monitor input): green has four levels.
static const uint8_t PAL[16][3] = {
    {0,0,0},{0,138,0},{0,196,0},{0,255,0},{0,0,222},{0,138,222},{0,196,222},{0,255,222},
    {222,0,0},{222,138,0},{222,196,0},{222,255,0},{222,0,222},{222,138,222},{222,196,222},{222,255,222},
};

static void save(const uint8_t *buf, const char *dir, const char *name) {
    char ppm[512], cmd[1200];
    snprintf(ppm, sizeof ppm, "%s/%s.ppm", dir, name);
    FILE *fp = fopen(ppm, "wb");
    if (!fp) { perror(ppm); exit(1); }
    fprintf(fp, "P6\n640 480\n255\n");
    for (int i = 0; i < 153600; i++) {
        fwrite(PAL[buf[i] & 15], 1, 3, fp);
        fwrite(PAL[buf[i] >> 4], 1, 3, fp);
    }
    fclose(fp);
    // "as seen": each pixel averaged with its 2x2 neighbours, roughly how the
    // eye blends the mixed-colour patterns on a monitor
    char ppm2[512];
    snprintf(ppm2, sizeof ppm2, "%s/%s_seen.ppm", dir, name);
    fp = fopen(ppm2, "wb");
    fprintf(fp, "P6\n640 480\n255\n");
    for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) {
        int s[3] = {0, 0, 0};
        for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
            int xx = x + dx < 640 ? x + dx : x, yy = y + dy < 480 ? y + dy : y;
            uint8_t byte = buf[(yy * 640 + xx) >> 1];
            const uint8_t *c = PAL[(xx & 1) ? byte >> 4 : byte & 15];
            for (int k = 0; k < 3; k++) s[k] += c[k];
        }
        uint8_t o[3] = { (uint8_t)(s[0] / 4), (uint8_t)(s[1] / 4), (uint8_t)(s[2] / 4) };
        fwrite(o, 1, 3, fp);
    }
    fclose(fp);
    snprintf(cmd, sizeof cmd, "sips -s format png '%s' --out '%s/%s_seen.png' >/dev/null && rm '%s'", ppm2, dir, name, ppm2);
    if (system(cmd) != 0) fprintf(stderr, "PNG conversion failed, kept %s\n", ppm2);
    snprintf(cmd, sizeof cmd, "sips -s format png '%s' --out '%s/%s.png' >/dev/null && rm '%s'", ppm, dir, name, ppm);
    if (system(cmd) != 0) fprintf(stderr, "PNG conversion failed, kept %s\n", ppm);
    else printf("wrote %s/%s.png\n", dir, name);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    static uint8_t buf[153600];
    current_draw_buffer = (char *)buf;
    fb = buf;
    render_init();
    game_init(12345);

    // scripted rider: menu, start, then S-turns
    struct { float t; const char *name; } shots[] = {
        { 0.5f, "1_menu" }, { 4.0f, "2_run_early" }, { 8.0f, "3_run_turn" }, { 12.0f, "4_run_fast" },
        { 16.0f, "5_run" }, { 20.0f, "6_run" }, { 24.0f, "7_run" }, { 600.0f, "never" },
    };
    unsigned next = 0;
    int waited_ms = 0;
    uint32_t frame = 0;
    for (int ms = 0; next < sizeof shots / sizeof shots[0]; ms += SKI_GAME_TICK_MS) {
        float t = ms / 1000.0f;
        // steer towards a heading that swings +-35 deg around straight downhill
        float target = 35.0f * sinf((t - 1.0f) * 0.9f);
        float steer = (target - fix2float15(game_view()->heading)) / 25.0f;
        if (steer > 0.9f) steer = 0.9f;
        if (steer < -0.9f) steer = -0.9f;
        if (t < 1.0f) steer = 0.0f;
        // between 13 s and 18 s, aim at the next obstacle to show a crash
        if (t > 13.0f && t < 18.0f) {
            const game_view_t *gv = game_view();
            for (int i = 0; i < gv->n_obj; i++) {
                const game_obj_t *o = &gv->obj[i];
                float z = fix2float15(o->z);
                if (o->kind == OBJ_ROCK && z > 0.5f && z < 14.0f) {
                    float want = (fix2float15(o->x) - fix2float15(gv->skier_x)) * 120.0f;
                    steer = (want - fix2float15(gv->heading)) / 20.0f;
                    if (steer > 0.9f) steer = 0.9f;
                    if (steer < -0.9f) steer = -0.9f;
                    break;
                }
            }
        }
        game_update(float2fix15(steer), t >= 1.0f && t < 1.05f, SKI_GAME_TICK_MS);
        // no body unit here: pretend the squat is done 1.5 s after a crash
        if (game_view()->waiting_body) {
            waited_ms += SKI_GAME_TICK_MS;
            if (waited_ms >= 1500) { game_body_completed(); waited_ms = 0; }
        }
        preview_now_us = (uint64_t)ms * 1000;

        render_frame_t fr;
        memset(&fr, 0, sizeof fr);
        fr.game = *game_view();
        fr.live = fr.ever = true;
        fr.angle = float2fix15(steer * 10.0f);
        fr.pkt_per_s = 100;
        if (game_view()->waiting_body) {        // a pretend squat: 50 cm down, then back up
            float u = waited_ms / 1500.0f;
            fr.body_live = true;
            fr.body_h = -0.5f * sinf(3.14159f * u);
            fr.body_down = u > 0.5f;
            fr.body_low = fr.body_down ? -0.5f : 0;
        }
        render_publish(&fr);
        render_one_frame(frame++);
        if (t >= shots[next].t) save(buf, dir, shots[next++].name);
        static int squat_shots = 0;
        if (game_view()->waiting_body && (waited_ms == 400 || waited_ms == 1104) && squat_shots < 2)
            save(buf, dir, squat_shots++ ? "11_squat_up" : "10_squat_down");
        static bool result_seen = false;
        if (!result_seen && game_view()->state == GS_RESULT && game_view()->state_ms > 500) {
            result_seen = true; save(buf, dir, "9_result");
            next = sizeof shots / sizeof shots[0];      // done
        }
        static uint32_t crash_seen = 0;
        if (game_view()->crash_ms > 0 && game_view()->crash_ms < 1200 && crash_seen < 1) {
            crash_seen++; save(buf, dir, "8_crash");
        }
    }
    return 0;
}
