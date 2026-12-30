/* XenonHearth: title screen, menus and pads. */
#include "xh_host.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

enum screen_t { SC_TITLE, SC_MAIN, SC_GAME, SC_PAUSE, SC_OPTIONS, SC_CONTROLS, SC_CONFIRM };
static screen_t s_sc = SC_TITLE, s_back;
static int s_sel;
#ifdef XH_UITEST
static bool s_started, s_showperf = true;
#else
static bool s_started, s_showperf;
#endif
static float s_time;

#define GOLD   0xFFF6D27Au
#define WHITE  0xFFFFFFFFu
#define GREY   0xFFB8B8C8u
#define PANEL  0xC8100C1Cu

/* ---------------------------------------------------------------- pads */

#ifdef XH_UITEST
extern "C" size_t xh_bram_read(const char *, uint8_t *, size_t);
extern "C" void xh_bram_write(const char *, const uint8_t *, size_t);
/* a build that presses its own buttons, for emulators without a pad (writes test data into the save!) */
static DWORD test_pad(DWORD i, XINPUT_STATE *st)
{
    static const WORD S = XINPUT_GAMEPAD_START, A = XINPUT_GAMEPAD_A, B = XINPUT_GAMEPAD_B, D = XINPUT_GAMEPAD_DPAD_DOWN, R = XINPUT_GAMEPAD_DPAD_RIGHT, K = XINPUT_GAMEPAD_BACK;
    static const WORD script[] = { 0, S, 0, 0, 0, D, D, A, R, D, D, D, R, D, D, A, B, B, A, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, K, D, D, D, A, B, K, S, 0, S, 0, S, A, 0, A, 0, A, 0, A, 0, A, 0, A, 0, A };
    static DWORD t0;
    if (i) return ERROR_DEVICE_NOT_CONNECTED;
    memset(st, 0, sizeof *st);
    if (machine_state() == MACHINE_LOADING) return ERROR_SUCCESS;
    if (!t0) t0 = GetTickCount();
    const DWORD t = GetTickCount() - t0, n = t / 1000;
    if (n < sizeof script / sizeof script[0] && t % 1000 < 200) st->Gamepad.wButtons = script[n];
    static DWORD last = ~0u;
    if (n != last) { last = n; xh_log("UI %u: screen %d row %d signed in %d busy %d guide %d '%s'\n", (unsigned)n, s_sc, s_sel, live_signed_in(), live_busy(), live_guide_open(), live_storage_text()); }
    if (n >= 30) live_award(0x001);
    static int saved;
    if (n == 34 && !saved++) {
        static uint8_t r[0x8000];
        xh_log("backup memory: had %d bytes, first %02x last %02x\n", (int)xh_bram_read("", r, sizeof r), r[0], r[0x7FFF]);
        for (int k = 0; k < 0x8000; k++) r[k] = (uint8_t)(k * 7 + 3);
        xh_bram_write("", r, sizeof r);
    }
    return ERROR_SUCCESS;
}
#define XInputGetState test_pad
#endif

static WORD s_held, s_hit;
static float s_repeat;
static bool s_pad_lost;

static WORD pad_buttons(const XINPUT_GAMEPAD *g)
{
    WORD b = g->wButtons;
    if (g->sThumbLY > 14000) b |= XINPUT_GAMEPAD_DPAD_UP;
    if (g->sThumbLY < -14000) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (g->sThumbLX > 14000) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (g->sThumbLX < -14000) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    return b;
}

/* Saturn pad word, active low: R L D U St A C B | R X Y Z L */
static uint16_t saturn_pad(const XINPUT_GAMEPAD *g)
{
    const WORD b = pad_buttons(g);
    const bool lt = g->bLeftTrigger > 60, rt = g->bRightTrigger > 60;
    uint16_t p = 0;
    if (b & XINPUT_GAMEPAD_DPAD_RIGHT) p |= 0x8000;
    if (b & XINPUT_GAMEPAD_DPAD_LEFT) p |= 0x4000;
    if (b & XINPUT_GAMEPAD_DPAD_DOWN) p |= 0x2000;
    if (b & XINPUT_GAMEPAD_DPAD_UP) p |= 0x1000;
    if ((p & 0xC000) == 0xC000) p &= 0x3FFF;
    if ((p & 0x3000) == 0x3000) p &= 0xCFFF;
    if (b & XINPUT_GAMEPAD_START) p |= 0x0800;
    if (g_set.pad == PAD_SATURN) {                      /* the Saturn's two rows: A B RB / X Y LB */
        if (b & XINPUT_GAMEPAD_A) p |= 0x0400;          /* A */
        if (b & XINPUT_GAMEPAD_B) p |= 0x0100;          /* B */
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) p |= 0x0200; /* C */
        if (b & XINPUT_GAMEPAD_X) p |= 0x0040;          /* X */
        if (b & XINPUT_GAMEPAD_Y) p |= 0x0020;          /* Y */
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) p |= 0x0010;  /* Z */
        if (lt) p |= 0x0008;                            /* L */
        if (rt) p |= 0x0080;                            /* R */
    } else {                                            /* everything the game uses most on the face */
        if (b & XINPUT_GAMEPAD_X) p |= 0x0400;          /* A */
        if (b & XINPUT_GAMEPAD_A) p |= 0x0100;          /* B */
        if (b & XINPUT_GAMEPAD_B) p |= 0x0200;          /* C */
        if (rt) p |= 0x0040;                            /* X */
        if (b & XINPUT_GAMEPAD_Y) p |= 0x0020;          /* Y */
        if (lt) p |= 0x0010;                            /* Z */
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) p |= 0x0008;  /* L */
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) p |= 0x0080; /* R */
    }
    return (uint16_t)~p;
}

static void read_pads()
{
    XINPUT_STATE st;
    WORD b = 0;
    s_pad_lost = false;
    if (live_user() < 0) {
        for (DWORD i = 0; i < XUSER_MAX_COUNT; i++)
            if (XInputGetState(i, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_A))) {
                b = st.Gamepad.wButtons;
                if (!s_held && !live_guide_open()) live_set_user((int)i);
                break;
            }
    } else if (XInputGetState((DWORD)live_user(), &st) == ERROR_SUCCESS) {
        b = pad_buttons(&st.Gamepad);
        machine_pad(s_sc == SC_GAME && !live_guide_open() ? saturn_pad(&st.Gamepad) : 0xFFFF);
    } else {
        s_pad_lost = true;
        machine_pad(0xFFFF);
    }
    if (live_guide_open()) b = 0;
    s_hit = b & ~s_held;
    if (b & 0xF && b == s_held) {
        s_repeat += 1.0f / 60;
        if (s_repeat > 0.4f) { s_repeat -= 0.1f; s_hit |= b & 0xF; }
    } else s_repeat = 0;
    s_held = b;
}

static bool hit(WORD b) { return (s_hit & b) != 0; }
#define OK_ hit(XINPUT_GAMEPAD_A)
#define BACK_ hit(XINPUT_GAMEPAD_B)

/* ---------------------------------------------------------------- drawing helpers */

static void go(screen_t s) { s_sc = s; s_sel = 0; s_hit = 0; }

static void background(float dim)
{
    const DWORD l = (DWORD)(dim * 255);
    if (g_narrow) {                                     /* no room for the artwork: a plain frame */
        const DWORD a = l << 24;
        gfx_rect(160, 0, 960, 720, 0xFF000000u);
        gfx_rect(160, 0, 960, 720, a | 0x4A0A1Cu);
        gfx_rect(196, 27, 888, 2, a | 0xF6D27Au);
        gfx_rect(196, 691, 888, 2, a | 0xF6D27Au);
        gfx_rect(196, 27, 2, 666, a | 0xF6D27Au);
        gfx_rect(1082, 27, 2, 666, a | 0xF6D27Au);
        return;
    }
    gfx_image(&g_tex_bezel, 0, 0, 1280, 720, 0xFF000000u | l << 16 | l << 8 | l);
}

static void panel(float x, float y, float w, float h)
{
    gfx_rect(x, y, w, h, PANEL);
    gfx_rect(x, y, w, 2, GOLD);
    gfx_rect(x, y + h - 2, w, 2, GOLD);
}

static void prompts(const char *s)
{
    gfx_rect(400, 636, 480, 36, 0xB0000000u);
    gfx_text(640, 640, 24, GREY, ALIGN_CENTER, s);
}

/* Returns the chosen row, or -1. */
static int menu(float x, float y, float w, const char *const *rows, int n)
{
    if (hit(XINPUT_GAMEPAD_DPAD_UP)) s_sel = (s_sel + n - 1) % n;
    if (hit(XINPUT_GAMEPAD_DPAD_DOWN)) s_sel = (s_sel + 1) % n;
    panel(x, y, w, n * 48.0f + 32);
    for (int i = 0; i < n; i++) {
        const float ry = y + 16 + i * 48.0f;
        if (i == s_sel) {
            const uint32_t a = (uint32_t)(90 + 40 * sinf(s_time * 4));
            gfx_rect(x + 8, ry, w - 16, 44, a << 24 | 0xC03050);
        }
        gfx_text(x + w / 2, ry + 5, 32, i == s_sel ? WHITE : GREY, ALIGN_CENTER, rows[i]);
    }
    return OK_ ? s_sel : -1;
}

/* ---------------------------------------------------------------- screens */

static void title()
{
    background(1.0f);
    if (!g_narrow) gfx_rect(240, 0, 800, 720, 0x90000000u);
    gfx_image(&g_tex_logo, 640 - g_tex_logo.w / 2.0f, 120, (float)g_tex_logo.w, (float)g_tex_logo.h, WHITE);
    if (machine_state() == MACHINE_FAILED) {
        panel(290, 400, 700, 170);
        gfx_text(640, 420, 28, GOLD, ALIGN_CENTER, "The game data could not be loaded");
        gfx_text(640, 465, 22, WHITE, ALIGN_CENTER, machine_error());
        gfx_text(640, 505, 20, GREY, ALIGN_CENTER, "Run tools\\prepare_disc.py on your own disc and build again.");
        if (hit(XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_B)) live_exit();
        prompts("B  Return to Xbox Live Arcade");
        return;
    }
    const uint32_t a = (uint32_t)(155 + 100 * sinf(s_time * 3));
    gfx_text(640, 480, 36, a << 24 | 0xFFFFFF, ALIGN_CENTER, machine_state() == MACHINE_LOADING ? "Loading" : "Press START");
    gfx_text(640, 655, 18, GREY, ALIGN_CENTER, "An unofficial fan port. Built on FireHearth by DanimanX.");
    if (machine_state() == MACHINE_READY && live_user() >= 0) {
        if (!live_signed_in()) live_signin_ui();
        go(SC_MAIN);
    }
}

static void main_menu()
{
    static const char *const rows[] = { "Play Game", "Achievements", "Help & Options", "Return to Arcade" };
    static const char *const rows2[] = { "Resume Game", "Achievements", "Help & Options", "Return to Arcade" };
    background(1.0f);
    if (!g_narrow) gfx_rect(240, 0, 800, 720, 0x90000000u);
    gfx_image(&g_tex_logo, 640 - g_tex_logo.w / 2.0f, 60, (float)g_tex_logo.w, (float)g_tex_logo.h, WHITE);
    const int k = menu(420, 340, 440, s_started ? rows2 : rows, 4);
    gfx_text(640, 600, 20, GOLD, ALIGN_CENTER, live_storage_text());
    prompts("A  Select     B  Back");
    if (BACK_) { if (s_started) return; live_set_user(-1); go(SC_TITLE); return; }
    if (k == 0 && !live_busy()) {
        if (!s_started) machine_restart();              /* start with this profile's backup memory */
        s_started = true;
        go(SC_GAME);
        audio_volume(g_set.volume);
        machine_run(true);
    } else if (k == 1) { if (live_signed_in()) live_show_achievements(); else live_signin_ui(); }
    else if (k == 2) { s_back = SC_MAIN; go(SC_OPTIONS); }
    else if (k == 3) live_exit();
}

static void draw_game(float dim)
{
    int w, h;
    if (const uint32_t *px = machine_picture(&w, &h)) { gfx_game_update(px, w, h); machine_picture_done(); }
    if (!g_narrow && g_set.border && g_set.aspect == ASPECT_43) background(dim);
    gfx_game_draw(dim);
}

static void game()
{
    draw_game(1.0f);
    if (hit(XINPUT_GAMEPAD_BACK) || live_guide_open() || s_pad_lost) { machine_run(false); go(SC_PAUSE); return; }
    if (hit(XINPUT_GAMEPAD_RIGHT_THUMB) && (s_held & XINPUT_GAMEPAD_LEFT_THUMB)) s_showperf = !s_showperf;
    if (s_showperf) {
        /* averages and worst case over half a second; 16.7 ms is full speed for each of them */
        static machine_perf_t p, sum;
        static float worst, pw;
        static int n;
        char t[160];
        machine_perf_t q;
        machine_perf(&q);
        sum.frame_ms += q.frame_ms; sum.wait_ms += q.wait_ms; sum.sound_ms += q.sound_ms; sum.sprite_ms += q.sprite_ms; sum.draw_ms += q.draw_ms;
        sum.dropped += q.dropped;
        if (q.frame_ms > worst) worst = q.frame_ms;
        if (++n >= 30) {
            p.frame_ms = sum.frame_ms / n; p.wait_ms = sum.wait_ms / n; p.sound_ms = sum.sound_ms / n; p.sprite_ms = sum.sprite_ms / n; p.draw_ms = sum.draw_ms / n;
            p.dropped = sum.dropped;
            pw = worst; worst = 0; n = 0;
            memset(&sum, 0, sizeof sum);
        }
        const float x = g_narrow ? 216.0f : 100.0f;
        gfx_rect(x - 10, 52, g_narrow ? 868.0f : 1100.0f, 90, 0xB0000000u);
        snprintf(t, sizeof t, "machine %.1f ms (worst %.1f, waits %.1f)   sound %.1f   sprites %.1f   picture %.1f",
                 p.frame_ms, pw, p.wait_ms, p.sound_ms, p.sprite_ms, p.draw_ms);
        gfx_text(x, 58, 22, WHITE, ALIGN_LEFT, t);
        snprintf(t, sizeof t, "dropped %d   audio %d   %s", p.dropped, audio_queued(), live_award_text());
        gfx_text(x, 84, 22, WHITE, ALIGN_LEFT, t);
        gfx_text(x, 110, 22, WHITE, ALIGN_LEFT, machine_progress());
    }
}

static void pause()
{
    static const char *const rows[] = { "Resume Game", "Achievements", "Help & Options", "Reset Game", "Return to Main Menu" };
    draw_game(0.35f);
    gfx_text(640, 150, 48, GOLD, ALIGN_CENTER, s_pad_lost ? "Please reconnect the controller" : "Paused");
    const int k = menu(420, 230, 440, rows, 5);
    gfx_text(640, 560, 20, GOLD, ALIGN_CENTER, live_storage_text());
    prompts("A  Select     B  Resume");
    if (s_pad_lost) return;
    if (k == 0 || BACK_ || hit(XINPUT_GAMEPAD_BACK)) { go(SC_GAME); machine_run(true); }
    else if (k == 1) { if (live_signed_in()) live_show_achievements(); else live_signin_ui(); }
    else if (k == 2) { s_back = SC_PAUSE; go(SC_OPTIONS); }
    else if (k == 3) go(SC_CONFIRM);
    else if (k == 4) go(SC_MAIN);
}

static void confirm()
{
    static const char *const rows[] = { "No, keep playing", "Yes, reset" };
    draw_game(0.35f);
    gfx_text(640, 200, 36, GOLD, ALIGN_CENTER, "Reset the game?");
    gfx_text(640, 250, 24, WHITE, ALIGN_CENTER, "Progress since your last in-game save will be lost.");
    const int k = menu(420, 310, 440, rows, 2);
    prompts("A  Select     B  Back");
    if (k == 0 || BACK_) go(SC_PAUSE);
    else if (k == 1) { machine_restart(); go(SC_GAME); machine_run(true); }
}

static void options()
{
    static const char *const aspects[] = { "Original (4:3)", "Full Screen", "Pixel Perfect" };
    static const char *const filters[] = { "Sharp", "Smooth", "Scanlines" };
    static const char *const pads[] = { "Saturn Layout", "Face Buttons" };
    char v[8][64];
    static const char *const names[] = { "Screen Size", "Picture", "Artwork Border", "Volume", "Controller", "View Controls", "Storage Device", "Done" };
    const int n = 8;
    int d = 0;
    if (s_started) draw_game(0.25f); else { background(0.6f); if (!g_narrow) gfx_rect(240, 0, 800, 720, 0x90000000u); }
    gfx_text(640, 80, 44, GOLD, ALIGN_CENTER, "Help & Options");
    if (hit(XINPUT_GAMEPAD_DPAD_UP)) s_sel = (s_sel + n - 1) % n;
    if (hit(XINPUT_GAMEPAD_DPAD_DOWN)) s_sel = (s_sel + 1) % n;
    if (hit(XINPUT_GAMEPAD_DPAD_LEFT)) d = -1;
    if (hit(XINPUT_GAMEPAD_DPAD_RIGHT)) d = 1;
    const bool a = OK_;
    if (a && s_sel < 5 && s_sel != 3) d = 1;
    if (d) switch (s_sel) {
    case 0:
        g_set.aspect = (g_set.aspect + d + ASPECT_COUNT) % ASPECT_COUNT;
        if (g_narrow && g_set.aspect == ASPECT_FULL) g_set.aspect = (g_set.aspect + d + ASPECT_COUNT) % ASPECT_COUNT;   /* the same as the original there */
        break;
    case 1: g_set.filter = (g_set.filter + d + FILTER_COUNT) % FILTER_COUNT; break;
    case 2: g_set.border = !g_set.border; break;
    case 3: g_set.volume += d * 10; if (g_set.volume < 0) g_set.volume = 0; if (g_set.volume > 100) g_set.volume = 100; audio_volume(g_set.volume); break;
    case 4: g_set.pad = (g_set.pad + d + PAD_COUNT) % PAD_COUNT; break;
    default: break;
    }
    snprintf(v[0], 64, "%s", aspects[g_narrow && g_set.aspect == ASPECT_43 ? ASPECT_FULL : g_set.aspect]);
    snprintf(v[1], 64, "%s", filters[g_set.filter]);
    snprintf(v[2], 64, "%s", g_narrow ? "Widescreen only" : g_set.aspect != ASPECT_43 ? "Original size only" : g_set.border ? "On" : "Off");
    snprintf(v[3], 64, "%d", (int)g_set.volume);
    snprintf(v[4], 64, "%s", pads[g_set.pad]);
    panel(320, 150, 640, n * 48.0f + 32);
    for (int i = 0; i < n; i++) {
        const float y = 166 + i * 48.0f;
        if (i == s_sel) gfx_rect(328, y, 624, 44, 0x80C03050u);
        const uint32_t c = i == s_sel ? WHITE : GREY;
        if (i < 5) { gfx_text(350, y + 6, 28, c, ALIGN_LEFT, names[i]); gfx_text(930, y + 6, 28, c, ALIGN_RIGHT, v[i]); }
        else gfx_text(640, y + 6, 28, c, ALIGN_CENTER, names[i]);
    }
    prompts("Left / Right  Change     A  Select     B  Done");
    if (a && s_sel == 5) { go(SC_CONTROLS); return; }
    if (a && s_sel == 6) { if (live_signed_in()) live_choose_device(true); else live_signin_ui(); }
    if (BACK_ || (a && s_sel == 7)) { live_save_settings(); go(s_back); }
}

static void controls()
{
    /* what each Saturn button does by default (the game's Settings, Change Operation) */
    static const char *const act[] = { "Move", "Pause / game menu", "Attack, talk (Saturn A)", "Jump (Saturn B)", "Cast magic (Saturn C)", "Dash (Saturn X)",
                                       "Map (Saturn Y)", "Select magic (Saturn Z)", "Switch knight (Saturn L / R)", "XenonHearth menu" };
    static const char *const sat[] = { "D-pad / Left Stick", "START", "A", "B", "RB", "X", "Y", "LB", "LT / RT", "BACK" };
    static const char *const face[] = { "D-pad / Left Stick", "START", "X", "A", "B", "RT", "Y", "LT", "LB / RB", "BACK" };
    const char *const *b = g_set.pad == PAD_SATURN ? sat : face;
    if (s_started) draw_game(0.25f); else { background(0.6f); if (!g_narrow) gfx_rect(240, 0, 800, 720, 0x90000000u); }
    gfx_text(640, 70, 44, GOLD, ALIGN_CENTER, "Controls");
    panel(290, 135, 700, 10 * 44.0f + 32);
    for (int i = 0; i < 10; i++) {
        gfx_text(320, 153 + i * 44.0f, 26, GOLD, ALIGN_LEFT, b[i]);
        gfx_text(960, 153 + i * 44.0f, 26, WHITE, ALIGN_RIGHT, act[i]);
    }
    prompts("B  Back");
    if (BACK_ || OK_) { s_sc = SC_OPTIONS; s_sel = 5; s_hit = 0; }
}

void ui_init() { settings_default(); }

void ui_frame()
{
    s_time += 1.0f / 60;
    live_update();
#ifndef XH_AUTOTEST
    if (live_user() < 0 && s_sc != SC_TITLE) go(SC_TITLE);
#endif
    static uint32_t profile;
    if (profile != live_profile()) {                    /* the running game belongs to the profile that started it */
        profile = live_profile();
        if (s_started) { machine_run(false); s_started = false; if (s_sc != SC_TITLE) go(SC_MAIN); }
    }
    read_pads();
    if (s_started) live_award(machine_achievements());
#ifdef XH_AUTOTEST
    if (machine_state() == MACHINE_READY && !s_started) { s_started = true; machine_run(true); }
    if (s_started) s_sc = SC_GAME;
#endif
    gfx_begin();
    switch (s_sc) {
    case SC_TITLE: title(); break;
    case SC_MAIN: main_menu(); break;
    case SC_GAME: game(); break;
    case SC_PAUSE: pause(); break;
    case SC_OPTIONS: options(); break;
    case SC_CONTROLS: controls(); break;
    case SC_CONFIRM: confirm(); break;
    }
    gfx_end();
}
