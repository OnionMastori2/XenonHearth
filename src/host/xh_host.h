/* XenonHearth: the Xbox 360 side. One header for all of src/host. */
#pragma once

#include <xtl.h>
#include <xam.h>
#include <stdint.h>

extern "C" {
#include "saturn.h"
#include "native.h"
#include "xh_mem.h"
}

void xh_log(const char *fmt, ...);

/* ---------------------------------------------------------------- settings (kept in the save) */
enum { ASPECT_43, ASPECT_FULL, ASPECT_INTEGER, ASPECT_COUNT };
enum { FILTER_SHARP, FILTER_SMOOTH, FILTER_SCANLINES, FILTER_COUNT };
enum { PAD_SATURN, PAD_FACE, PAD_COUNT };

struct settings_t {
    uint32_t magic;                 /* 'XHS1' */
    int32_t aspect, filter, border, volume, pad;
    int32_t reserved[10];
};
extern settings_t g_set;
void settings_default();

/* ---------------------------------------------------------------- gfx */
struct tex_t { IDirect3DTexture9 *t; int w, h; };

bool gfx_init();
void gfx_begin();
void gfx_end();                     /* Present, waits for vertical blank */
bool gfx_texture(tex_t *t, int w, int h, const uint32_t *argb);
void gfx_rect(float x, float y, float w, float h, uint32_t argb);
void gfx_image(const tex_t *t, float x, float y, float w, float h, uint32_t argb);
/* The game's picture: newest pixels, 0x00RRGGBB. */
void gfx_game_update(const uint32_t *px, int w, int h);
void gfx_game_draw(float dim);
extern int g_game_w, g_game_h;
extern bool g_narrow;               /* 4:3 display: only x = 160..1120 of 1280 is on screen */
enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };
float gfx_text(float x, float y, float size, uint32_t argb, int align, const char *s);
extern tex_t g_tex_bezel, g_tex_logo;

/* ---------------------------------------------------------------- audio */
bool audio_init();
int audio_queued();                 /* buffers waiting in the voice */
void audio_submit(const int16_t *stereo, int frames);
void audio_pause(bool on);
void audio_volume(int percent);

/* ---------------------------------------------------------------- the Saturn, on its own threads */
enum machine_state_t { MACHINE_LOADING, MACHINE_READY, MACHINE_FAILED };
void machine_start();
machine_state_t machine_state();
const char *machine_error();
void machine_run(bool on);          /* pausing returns once the machine has stopped */
void machine_restart();             /* power cycle; only while paused */
void machine_pad(uint16_t bits);    /* active-low Saturn pad word */
/* Newest finished picture, or NULL if there is none since the last call. Give it back. */
const uint32_t *machine_picture(int *w, int *h);
void machine_picture_done();
uint32_t machine_achievements();    /* bit n: achievement n + 1 has been earned this session */
struct machine_perf_t { float frame_ms, wait_ms, sound_ms, sprite_ms, draw_ms; int dropped; };
const char *machine_progress();     /* stage and party, for the timings screen */
void machine_perf(machine_perf_t *p);

/* ---------------------------------------------------------------- profile, saves, achievements */
void live_init();
void live_update();                 /* once per picture; polls notifications and finished requests */
int live_user();                    /* active user index, or -1 */
uint32_t live_profile();            /* changes whenever another profile (or none) takes over */
void live_set_user(int pad);
bool live_signed_in();
bool live_guide_open();
void live_signin_ui();
void live_choose_device(bool force);
bool live_busy();                   /* loading a save: do not start the game yet */
void live_save_settings();
void live_award(uint32_t mask);
const char *live_award_text();
void live_show_achievements();
void live_exit();
const char *live_storage_text();

/* ---------------------------------------------------------------- front end */
void ui_init();
/* Runs one picture's worth of menus; pads are read here. */
void ui_frame();
