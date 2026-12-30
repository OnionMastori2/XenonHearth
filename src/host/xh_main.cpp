/* XenonHearth: Magic Knight Rayearth (Sega Saturn) for the Xbox 360. Entry point. */
#include "xh_host.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

extern "C" unsigned long DbgPrint(const char *fmt, ...);    /* xboxkrnl: the kernel debugger's and Xenia's log */

void xh_log(const char *fmt, ...)
{
    char s[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s - 1, fmt, ap);
    va_end(ap);
    s[sizeof s - 1] = 0;
    DbgPrint("%s", s);
}

static bool load_picture(const char *path, tex_t *t)
{
    HANDLE h = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { xh_log("missing %s\n", path); return false; }
    const DWORD n = GetFileSize(h, NULL);
    DWORD got = 0;
    uint8_t *b = (uint8_t *)malloc(n);
    const BOOL ok = b && ReadFile(h, b, n, &got, NULL) && got == n;
    CloseHandle(h);
    int w = 0, ht = 0, comp;
    uint8_t *px = ok ? stbi_load_from_memory(b, (int)n, &w, &ht, &comp, 4) : NULL;
    free(b);
    if (!px) { xh_log("cannot decode %s\n", path); return false; }
    uint32_t *argb = (uint32_t *)px;                    /* same size: convert in place */
    for (int i = 0; i < w * ht; i++) {
        const uint8_t *p = px + i * 4;
        argb[i] = (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    }
    const bool made = gfx_texture(t, w, ht, argb);
    stbi_image_free(px);
    return made;
}

int __cdecl main()
{
    xh_log("XenonHearth\n");
    ui_init();
    if (!gfx_init()) { xh_log("no graphics\n"); return 1; }
    xh_log("graphics ready\n");
    load_picture("game:\\media\\border.jpg", &g_tex_bezel);
    load_picture("game:\\media\\logo.png", &g_tex_logo);
    live_init();
    audio_init();
    xh_log("audio ready\n");
    machine_start();
    for (;;) ui_frame();
}
