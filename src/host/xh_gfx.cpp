/* XenonHearth: Direct3D. Everything on screen is a textured or plain rectangle in 1280x720. On a 4:3
 * display the middle 960x720 of that is the whole screen: x runs from 160 to 1120. */
#include "xh_host.h"
#include <string.h>
#include <math.h>
#include "xh_font.h"
#include "xh_shaders.h"

static IDirect3D9 *s_d3d;
static IDirect3DDevice9 *s_dev;
static IDirect3DVertexShader9 *s_vs;
static IDirect3DPixelShader9 *s_ps_tex, *s_ps_game;
static IDirect3DVertexDeclaration9 *s_decl;
static tex_t s_white, s_font, s_game;
tex_t g_tex_bezel, g_tex_logo;
int g_game_w = 320, g_game_h = 224;
bool g_narrow;

struct vertex_t { float x, y, u, v; DWORD c; };

bool gfx_texture(tex_t *t, int w, int h, const uint32_t *argb)
{
    D3DLOCKED_RECT r;
    if (FAILED(s_dev->CreateTexture((UINT)w, (UINT)h, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_MANAGED, &t->t, NULL))) return false;
    t->w = w;
    t->h = h;
    t->t->LockRect(0, &r, NULL, 0);
    for (int y = 0; y < h; y++) {
        if (argb) memcpy((uint8_t *)r.pBits + y * r.Pitch, argb + y * w, (size_t)w * 4);
        else memset((uint8_t *)r.pBits + y * r.Pitch, 0, (size_t)w * 4);
    }
    t->t->UnlockRect(0);
    return true;
}

bool gfx_init()
{
    s_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!s_d3d) return false;
    D3DPRESENT_PARAMETERS pp;
    ZeroMemory(&pp, sizeof pp);
    /* 720 lines, as wide as the display is: the console scales that to the TV's mode. A 16:9 picture
     * would be letterboxed on a 4:3 display. */
    XVIDEO_MODE vm;
    ZeroMemory(&vm, sizeof vm);
    XGetVideoMode(&vm);
    g_narrow = !vm.fIsWideScreen;
    xh_log("display %ux%u %s\n", (unsigned)vm.dwDisplayWidth, (unsigned)vm.dwDisplayHeight, g_narrow ? "4:3" : "16:9");
    pp.BackBufferWidth = g_narrow ? 960 : 1280;
    if (g_narrow) pp.Flags |= D3DPRESENTFLAG_NO_LETTERBOX;
    pp.BackBufferHeight = 720;
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.FrontBufferFormat = D3DFMT_LE_X8R8G8B8;
    pp.MultiSampleType = D3DMULTISAMPLE_NONE;
    pp.BackBufferCount = 1;
    pp.EnableAutoDepthStencil = FALSE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    HRESULT hr = s_d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &s_dev);
    if (FAILED(hr)) { xh_log("CreateDevice %08x\n", (unsigned)hr); return false; }

    if (FAILED(s_dev->CreateVertexShader(g_shader_vs, &s_vs)) || FAILED(s_dev->CreatePixelShader(g_shader_tex, &s_ps_tex))
        || FAILED(s_dev->CreatePixelShader(g_shader_game, &s_ps_game))) { xh_log("shaders\n"); return false; }
    static const D3DVERTEXELEMENT9 el[] = {
        { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
        D3DDECL_END()
    };
    s_dev->CreateVertexDeclaration(el, &s_decl);

    static const uint32_t white[4] = { ~0u, ~0u, ~0u, ~0u };
    if (!gfx_texture(&s_white, 2, 2, white) || !gfx_texture(&s_game, 704, 256, NULL)) return false;
    uint32_t *px = (uint32_t *)malloc(XH_FONT_W * XH_FONT_H * 4);
    for (int i = 0; i < XH_FONT_W * XH_FONT_H; i++) {
        const uint32_t a = (xh_font_px[i / 2] >> (i & 1 ? 0 : 4)) & 0xF;
        px[i] = (a * 0x11) << 24 | 0xFFFFFF;
    }
    const bool ok = gfx_texture(&s_font, XH_FONT_W, XH_FONT_H, px);
    free(px);
    return ok;
}

static void quad(const tex_t *t, float x, float y, float w, float h, float u0, float v0, float u1, float v1, DWORD c)
{
    if (g_narrow) { x = (x - 160) * (4 / 3.0f); w *= 4 / 3.0f; }        /* the shader takes 1280 as the full width */
    const vertex_t q[4] = { { x, y, u0, v0, c }, { x + w, y, u1, v0, c }, { x, y + h, u0, v1, c }, { x + w, y + h, u1, v1, c } };
    s_dev->SetTexture(0, t->t);
    s_dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
}

void gfx_begin()
{
    s_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
    s_dev->SetVertexShader(s_vs);
    s_dev->SetPixelShader(s_ps_tex);
    s_dev->SetVertexDeclaration(s_decl);
    s_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    s_dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    s_dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    s_dev->SetRenderState(D3DRS_VIEWPORTENABLE, TRUE);
    s_dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    s_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    s_dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    s_dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}

void gfx_end() { s_dev->Present(NULL, NULL, NULL, NULL); }

void gfx_rect(float x, float y, float w, float h, uint32_t c) { quad(&s_white, x, y, w, h, 0.5f, 0.5f, 0.5f, 0.5f, c); }
void gfx_image(const tex_t *t, float x, float y, float w, float h, uint32_t c) { if (t->t) quad(t, x, y, w, h, 0, 0, 1, 1, c); }

void gfx_game_update(const uint32_t *px, int w, int h)
{
    D3DLOCKED_RECT r;
    if (w > 704 || h > 256) return;
    s_dev->SetTexture(0, NULL);
    if (FAILED(s_game.t->LockRect(0, &r, NULL, 0))) return;
    for (int y = 0; y < h; y++) {
        uint32_t *d = (uint32_t *)((uint8_t *)r.pBits + y * r.Pitch);
        memcpy(d, px + y * w, (size_t)w * 4);
        d[w < 704 ? w : 703] = px[y * w + w - 1];       /* the filter may touch one pixel more */
    }
    if (h < 256) memcpy((uint8_t *)r.pBits + h * r.Pitch, (uint8_t *)r.pBits + (h - 1) * r.Pitch, (size_t)(w + (w < 704)) * 4);
    s_game.t->UnlockRect(0);
    g_game_w = w;
    g_game_h = h;
}

void gfx_game_draw(float dim)
{
    float w = 960, h = 720;
    if (!g_narrow && g_set.aspect == ASPECT_43 && g_set.border && g_tex_bezel.t) { w = 846; h = 634; }    /* the border's opening */
    if (g_set.aspect == ASPECT_FULL && !g_narrow) w = 1280;
    else if (g_set.aspect == ASPECT_INTEGER) {
        const int gw = g_game_w > 352 ? g_game_w / 2 : g_game_w;
        int n = 720 / g_game_h;
        while (n > 1 && gw * n > (g_narrow ? 960 : 1280)) n--;
        h = (float)(g_game_h * n);
        w = (float)(gw * n);
    }
    const float x = floorf((1280 - w) / 2), y = floorf((720 - h) / 2);
    const float size[4] = { 704.0f, 256.0f, w / g_game_w, h / g_game_h };
    const float mode[4] = { g_set.filter == FILTER_SMOOTH ? 0.0f : 1.0f, g_set.filter == FILTER_SCANLINES ? 1.8f : 0.0f, 1 / 704.0f, 1 / 256.0f };
    const DWORD l = (DWORD)(dim * 255.0f + 0.5f);
    s_dev->SetPixelShader(s_ps_game);
    s_dev->SetPixelShaderConstantF(0, size, 1);
    s_dev->SetPixelShaderConstantF(1, mode, 1);
    s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);          /* the machine's pixels carry no alpha */
    quad(&s_game, x, y, w, h, 0, 0, g_game_w / 704.0f, g_game_h / 256.0f, 0xFF000000u | l << 16 | l << 8 | l);
    s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    s_dev->SetPixelShader(s_ps_tex);
}

/* ---------------------------------------------------------------- text */

static const xh_glyph_t *glyph(const char **s)
{
    unsigned c = (uint8_t)*(*s)++;
    return &xh_glyphs[c >= 32 && c < 32 + XH_FONT_GLYPHS ? c - 32 : '?' - 32];
}

float gfx_text(float x, float y, float size, uint32_t c, int align, const char *s)
{
    const float k = size / XH_FONT_SIZE;
    float w = 0;
    for (const char *p = s; *p;) w += glyph(&p)->adv * k;
    if (align == ALIGN_CENTER) x -= w / 2;
    else if (align == ALIGN_RIGHT) x -= w;
    const uint32_t shadow = ((c >> 24) * 3 / 4) << 24;
    for (int pass = 0; pass < 2; pass++) {
        float px = x + (pass ? 0 : size / 16), py = y + (pass ? 0 : size / 16);
        for (const char *p = s; *p;) {
            const xh_glyph_t *g = glyph(&p);
            if (g->w) quad(&s_font, px + g->ox * k, py + g->oy * k, g->w * k, g->h * k,
                           (float)g->x / XH_FONT_W, (float)g->y / XH_FONT_H, (float)(g->x + g->w) / XH_FONT_W, (float)(g->y + g->h) / XH_FONT_H,
                           pass ? c : shadow);
            px += g->adv * k;
        }
    }
    return w;
}
