// vSRO 1.188 compatibility layer for NVIDIA RTX Remix.
// Installed as d3d9.dll; forwards everything to Remix's own d3d9.dll, renamed to d3d9_remix.dll.
// Fixes: ground textures, holes under ground effects, walls that vanish while moving, characters losing ray tracing,
// wrong and hard-edged normals, glow covering the path-traced image, sun and moon direction.
// Build: zig cc -target x86-windows-gnu -shared -O2 -Wall -s -o d3d9.dll vsro_compat.c d3d9.def -lgdi32 -luser32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <math.h>
#include <stdlib.h>
#include "lamps.h"

static HMODULE g_real;
static IDirect3DDevice9Vtbl o; // original device functions

// The bridge's GetFVF keeps the old value after SetVertexDeclaration, so remember which of the two is active.
static DWORD g_fvf; // 0 when a vertex declaration is in use
static HRESULT WINAPI hSetFVF(IDirect3DDevice9 *d, DWORD f) { g_fvf = f; return o.SetFVF(d, f); }
static HRESULT WINAPI hSetVertexDeclaration(IDirect3DDevice9 *d, IDirect3DVertexDeclaration9 *v) { if (v) g_fvf = 0; return o.SetVertexDeclaration(d, v); }

// ---- Glow: the client can draw the world into a screen-sized texture, blur it and paste it over the screen. ----
// The paste would cover the path-traced image, so draw the world straight to the back buffer and drop the paste.
static int backBufferDesc(IDirect3DDevice9 *d, D3DSURFACE_DESC *bd, IDirect3DSurface9 **bb) {
    if (FAILED(o.GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, bb)) || !*bb) return 0;
    if (SUCCEEDED(IDirect3DSurface9_GetDesc(*bb, bd))) return 1;
    IDirect3DSurface9_Release(*bb); return 0;
}
// The Remix bridge can hand out several wrappers for the back buffer, so pointers cannot be compared.
static int isScreen(IDirect3DSurface9 *s, const D3DSURFACE_DESC *b) {
    D3DSURFACE_DESC a; IDirect3DTexture9 *own = NULL;
    if (SUCCEEDED(IDirect3DSurface9_GetContainer(s, &IID_IDirect3DTexture9, (void**)&own)) && own) { IDirect3DTexture9_Release(own); return 0; }
    return SUCCEEDED(IDirect3DSurface9_GetDesc(s, &a)) && a.Width == b->Width && a.Height == b->Height;
}
static float g_widen; // the face picture is square, but the client draws it in the shape of the window: on a wide screen it gets squeezed
static int g_onScreen = 1; // is the client drawing the main view, or an off-screen picture such as a reflection?
static HRESULT setSceneTarget(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s) {
    D3DSURFACE_DESC a, b; IDirect3DSurface9 *bb = NULL; IDirect3DTexture9 *own = NULL; HRESULT r;
    if (!i) { g_onScreen = 1; g_widen = 0.f; }
    if (i || !s || FAILED(IDirect3DSurface9_GetContainer(s, &IID_IDirect3DTexture9, (void**)&own)) || !own) return o.SetRenderTarget(d, i, s);
    IDirect3DTexture9_Release(own);
    if (FAILED(IDirect3DSurface9_GetDesc(s, &a)) || !backBufferDesc(d, &b, &bb)) return o.SetRenderTarget(d, i, s);
    g_onScreen = a.Width == b.Width && a.Height == b.Height;
    if (!i && a.Width == a.Height && a.Width <= 256 && b.Height) g_widen = (float)b.Width / (float)b.Height;
    r = o.SetRenderTarget(d, i, g_onScreen ? bb : s);
    IDirect3DSurface9_Release(bb); return r;
}
static int isGlowPaste(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, const BYTE *v, UINT st) {
    DWORD f = g_fvf; IDirect3DBaseTexture9 *tex = NULL; D3DSURFACE_DESC a, b; IDirect3DSurface9 *bb = NULL, *rt = NULL; int hit = 0;
    if (t != D3DPT_TRIANGLEFAN || n != 2 || !v || st < 16) return 0;
    if ((f & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW) return 0;
    o.GetTexture(d, 0, &tex); if (!tex) return 0;
    if (IDirect3DBaseTexture9_GetType(tex) == D3DRTYPE_TEXTURE && SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9*)tex, 0, &a)) && (a.Usage & D3DUSAGE_RENDERTARGET)
        && SUCCEEDED(o.GetRenderTarget(d, 0, &rt)) && rt) {
        if (backBufferDesc(d, &b, &bb)) {
            if (isScreen(rt, &b)) { float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
                for (int i = 0; i < 4; i++) { const float *p = (const float*)(v + i * st); x0 = fminf(x0, p[0]); x1 = fmaxf(x1, p[0]); y0 = fminf(y0, p[1]); y1 = fmaxf(y1, p[1]); }
                hit = x1 - x0 >= 0.95f * b.Width && y1 - y0 >= 0.6f * b.Height; }
            IDirect3DSurface9_Release(bb); }
        IDirect3DSurface9_Release(rt); }
    IDirect3DBaseTexture9_Release(tex); return hit;
}
// ---- Name labels: the client draws character, label, character, label... Remix ends ray tracing at the first ----
// screen-space draw, so every character after the first label would be rasterized. Labels (screen-space, depth test on;
// the HUD has it off) are stored and drawn when the 3D part of the frame is over.
static const D3DRENDERSTATETYPE kRs[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_ALPHATESTENABLE, D3DRS_ALPHAREF,
    D3DRS_ALPHAFUNC, D3DRS_TEXTUREFACTOR, D3DRS_CULLMODE, D3DRS_FOGENABLE, D3DRS_LIGHTING, D3DRS_SPECULARENABLE, D3DRS_COLORWRITEENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_STENCILENABLE };
static const D3DTEXTURESTAGESTATETYPE kLts[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS };
static const D3DSAMPLERSTATETYPE kLss[] = { D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_MAGFILTER, D3DSAMP_MINFILTER, D3DSAMP_MIPFILTER };
#define COUNT(a) (sizeof(a) / sizeof *(a))
typedef struct { DWORD rs[COUNT(kRs)], ts[2][COUNT(kLts)], ss[COUNT(kLss)]; IDirect3DBaseTexture9 *tex; } LabelState;
typedef struct { LabelState s; D3DPRIMITIVETYPE type; UINT prims; DWORD fvf; UINT stride; BYTE v[4 * 40]; } Label;
#define MAX_LABELS 8192
static Label *g_labels; static unsigned g_nlabels; static int g_worldSent;

static void readState(IDirect3DDevice9 *d, LabelState *s) {
    for (unsigned i = 0; i < COUNT(kRs); i++) o.GetRenderState(d, kRs[i], &s->rs[i]);
    for (int g = 0; g < 2; g++) for (unsigned i = 0; i < COUNT(kLts); i++) o.GetTextureStageState(d, g, kLts[i], &s->ts[g][i]);
    for (unsigned i = 0; i < COUNT(kLss); i++) o.GetSamplerState(d, 0, kLss[i], &s->ss[i]);
    s->tex = NULL; o.GetTexture(d, 0, &s->tex);
}
// Only sends what differs from the state that is active now.
static void applyState(IDirect3DDevice9 *d, const LabelState *s, const LabelState *now) {
    for (unsigned i = 0; i < COUNT(kRs); i++) if (s->rs[i] != now->rs[i]) o.SetRenderState(d, kRs[i], s->rs[i]);
    for (int g = 0; g < 2; g++) for (unsigned i = 0; i < COUNT(kLts); i++) if (s->ts[g][i] != now->ts[g][i]) o.SetTextureStageState(d, g, kLts[i], s->ts[g][i]);
    for (unsigned i = 0; i < COUNT(kLss); i++) if (s->ss[i] != now->ss[i]) o.SetSamplerState(d, 0, kLss[i], s->ss[i]);
    if (s->tex != now->tex) o.SetTexture(d, 0, s->tex);
}
static void flushLabels(IDirect3DDevice9 *d) {
    LabelState old, now; IDirect3DVertexShader9 *vs = NULL; IDirect3DPixelShader9 *ps = NULL; IDirect3DVertexDeclaration9 *decl = NULL; IDirect3DVertexBuffer9 *vb = NULL; UINT off = 0, st = 0;
    unsigned n = g_nlabels; if (!n) return;
    g_nlabels = 0;
    readState(d, &old); now = old;
    o.GetVertexShader(d, &vs); o.GetPixelShader(d, &ps); o.GetVertexDeclaration(d, &decl); o.GetStreamSource(d, 0, &vb, &off, &st);
    if (vs) o.SetVertexShader(d, NULL);
    if (ps) o.SetPixelShader(d, NULL);
    for (unsigned i = 0; i < n; i++) { Label *l = &g_labels[i];
        applyState(d, &l->s, &now); now = l->s;
        o.SetFVF(d, l->fvf); o.DrawPrimitiveUP(d, l->type, l->prims, l->v, l->stride); }
    applyState(d, &old, &now);
    for (unsigned i = 0; i < n; i++) if (g_labels[i].s.tex) IDirect3DBaseTexture9_Release(g_labels[i].s.tex);
    if (old.tex) IDirect3DBaseTexture9_Release(old.tex);
    if (g_fvf) o.SetFVF(d, g_fvf); else if (decl) o.SetVertexDeclaration(d, decl);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
    if (vs) { o.SetVertexShader(d, vs); IDirect3DVertexShader9_Release(vs); }
    if (ps) { o.SetPixelShader(d, ps); IDirect3DPixelShader9_Release(ps); }
    o.SetStreamSource(d, 0, vb, off, st); if (vb) IDirect3DVertexBuffer9_Release(vb); // DrawPrimitiveUP clears stream 0
}
// Text is a fan of two triangles; the underline of the name under the mouse is made of single lines.
static UINT labelVerts(D3DPRIMITIVETYPE t, UINT n) {
    UINT c = t == D3DPT_LINELIST ? n * 2 : t == D3DPT_LINESTRIP ? n + 1 : t == D3DPT_TRIANGLELIST ? n * 3 : t == D3DPT_TRIANGLESTRIP || t == D3DPT_TRIANGLEFAN ? n + 2 : 0;
    return n && n <= 4 && c <= 4 ? c : 0;
}
// Stores a label and returns 1, or returns 0 when the draw has to happen now. up = vertices, or NULL to read the vertex buffer.
static int holdLabel(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT start, UINT n, const void *up, UINT stride) {
    DWORD f = g_fvf, z = 0; IDirect3DVertexShader9 *vs = NULL; IDirect3DPixelShader9 *ps = NULL; IDirect3DVertexBuffer9 *vb = NULL; UINT off = 0; void *p = NULL; Label *l; int ok = 0; UINT nv = labelVerts(t, n);
    if (!g_onScreen) return 0;
    if ((f & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW) return 0;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return 0; }
    o.GetPixelShader(d, &ps); if (ps) IDirect3DPixelShader9_Release(ps);
    o.GetRenderState(d, D3DRS_ZENABLE, &z);
    if (!g_labels) g_labels = malloc(MAX_LABELS * sizeof *g_labels);
    if (!z || ps || !nv || !g_labels || g_nlabels == MAX_LABELS) { flushLabels(d); return 0; } // HUD: the 3D part is over
    l = &g_labels[g_nlabels];
    if (up) { if (stride <= 40) { memcpy(l->v, up, nv * stride); ok = 1; } }
    else if (SUCCEEDED(o.GetStreamSource(d, 0, &vb, &off, &stride)) && vb) {
        if (stride && stride <= 40 && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, off + start * stride, nv * stride, &p, D3DLOCK_READONLY)) && p) { memcpy(l->v, p, nv * stride); IDirect3DVertexBuffer9_Unlock(vb); ok = 1; }
        IDirect3DVertexBuffer9_Release(vb); }
    if (!ok) { flushLabels(d); return 0; }
    l->type = t; l->prims = n; l->fvf = f; l->stride = stride; readState(d, &l->s); g_nlabels++;
    return 1;
}
// ---- Draw distance, with sliders that show while the Remix menu is open ----
// Small objects (benches, fences...): the client fades them out beyond a fixed 480 units and only looks for them in the nine nearest
// map blocks. Both constants (the distance and its square) are read by one instruction each. The block limit is one jump in two functions.
// Everything else: the view distance of the game's own options, but never more than 2500. All of this is changed in memory only.
#define DIST_MAX 8000
#define PANEL_W 440
#define PANEL_H 116
#define BAR_X 24
#define BAR_Y(i) (42 + (i) * 52)
#define VIEW_FAR ((float*)0x01104079) // sky object 0x1101950 + 0x2729: far plane, also sets which map blocks are loaded
#define VIEW_OBJ ((float*)0x00EC54B0)
static const struct { const char *text, *key; int min; } kDist[2] = { { "Small object draw distance", "SmallObjectDistance", 480 }, { "Large object draw distance", "LargeObjectDistance", 2500 } };
static HMODULE g_self; static HWND g_wnd; static UINT g_menuMsg; static int g_menuOpen, g_dist[2] = { 480, 2500 }, g_distOk;
static int g_mx, g_my, g_mDown, g_drag; static RECT g_panel; // mouse and slider position in window pixels
static const float *skyClock(void);

static const char *iniPath(void) {
    static char path[MAX_PATH + 24]; char *e;
    if (!path[0]) { GetModuleFileNameA(g_self, path, MAX_PATH); e = strrchr(path, '\\'); strcpy(e ? e + 1 : path, "vsro_compat.ini"); }
    return path;
}
static int patch(DWORD at, const void *data, SIZE_T n) {
    DWORD old; if (!VirtualProtect((void*)at, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy((void*)at, data, n); VirtualProtect((void*)at, n, old, &old); FlushInstructionCache(GetCurrentProcess(), (void*)at, n); return 1;
}
static void setDistance(int i, int v) {
    float f[2];
    v = v < kDist[i].min ? kDist[i].min : v > DIST_MAX ? DIST_MAX : v;
    if (!g_distOk) return;
    g_dist[i] = v;
    if (!i) { f[0] = (float)v * v; f[1] = (float)v; patch(0xDE4F60, f, 8); }
    if (g_dist[0] > g_dist[1]) { if (i) setDistance(0, v); else g_dist[1] = v; } // small objects cannot reach further than the rest
}
// Every frame, because the client writes its own values again when its options change.
static void keepDistance(void) {
    static float baseFar, baseObj, myFar; float obj, far_;
    if (!g_distOk) return;
    if (*VIEW_FAR != myFar) { baseFar = *VIEW_FAR; baseObj = *VIEW_OBJ; }
    obj = g_dist[1] > kDist[1].min && g_dist[1] > baseObj ? (float)g_dist[1] : baseObj;
    far_ = obj / 0.8f > baseFar && obj > baseObj ? obj / 0.8f : baseFar;
    *VIEW_FAR = myFar = far_; *VIEW_OBJ = obj;
}
static void saveDistance(void) { for (int i = 0; i < 2; i++) { char v[16]; wsprintfA(v, "%d", g_dist[i]); WritePrivateProfileStringA("vsro", kDist[i].key, v, iniPath()); } }
// The GM console opens on the character ~. On keyboards where that is a dead key (US-International and others) Windows holds it back
// until the next key, so the console never opens. For game masters the character is passed on at once.
static int isTilde(const MSG *m) {
    static const BYTE sig[] = { 0x8A, 0x81, 0x90, 0x20, 0x00, 0x00, 0x24, 0x01, 0xC3 }; BYTE keys[256], *me; WCHAR c[8] = { 0 };
    if (!skyClock() || !(GetKeyState(VK_SHIFT) & 0x8000) || IsBadReadPtr((void*)0x9D4C40, 9) || memcmp((void*)0x9D4C40, sig, 9)) return 0;
    memcpy(&me, (void*)0xEEF5EC, 4); if (!me || IsBadReadPtr(me + 0x2090, 1) || !(me[0x2090] & 1)) return 0;
    if (!GetKeyboardState(keys)) return 0;
    return ToUnicodeEx((UINT)m->wParam, (m->lParam >> 16) & 0xFF, keys, c, 8, 4, GetKeyboardLayout(0)) < 0 && c[0] == '~'; // 4 = do not change the keyboard state
}
// Remix posts a message to the game window when its menu opens or closes. While it is open Remix hides the mouse from
// GetAsyncKeyState, so the slider reads the mouse messages. Messages meant for the slider are not passed on.
static LRESULT CALLBACK menuHook(int code, WPARAM w, LPARAM l) {
    MSG *m = (MSG*)l;
    if (code == HC_ACTION && w == PM_REMOVE && m->message == WM_KEYDOWN && isTilde(m)) { m->message = WM_CHAR; m->wParam = '~'; }
    if (code == HC_ACTION && g_menuMsg && m->message == g_menuMsg) { g_menuOpen = m->wParam & 1; g_mDown = g_drag = 0; }
    if (code == HC_ACTION && g_menuOpen && m->hwnd == g_wnd && (m->message == WM_MOUSEMOVE || m->message == WM_LBUTTONDOWN || m->message == WM_LBUTTONDBLCLK || m->message == WM_LBUTTONUP)) {
        POINT p = { (short)LOWORD(m->lParam), (short)HIWORD(m->lParam) }; int mine = g_drag;
        g_mx = p.x; g_my = p.y;
        if (m->message == WM_LBUTTONUP) g_mDown = 0;
        else if (m->message != WM_MOUSEMOVE && PtInRect(&g_panel, p)) { g_mDown = 1; g_drag = p.y < (g_panel.top + g_panel.bottom) / 2 ? 1 : 2; mine = 1; }
        if (mine && m->message != WM_MOUSEMOVE && w == PM_REMOVE) m->message = WM_NULL;
    }
    return CallNextHookEx(NULL, code, w, l);
}
static void startDistance(HWND w) {
    static const BYTE a[] = { 0xD9, 0x05, 0x64, 0x4F, 0xDE, 0x00 }, b[] = { 0xD9, 0x05, 0x60, 0x4F, 0xDE, 0x00 }, c[] = { 0x83, 0xF8, 0x09, 0x0F, 0x8D }, nop[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    if (g_wnd || !w) return;
    g_wnd = w; g_menuMsg = RegisterWindowMessageA("UWM_REMIX_UIACTIVE_MSG");
    SetWindowsHookExA(WH_GETMESSAGE, menuHook, NULL, GetWindowThreadProcessId(w, NULL));
    if (!skyClock() || IsBadReadPtr((void*)0xA2D65A, 9) || IsBadReadPtr((void*)0xA1E73A, 9) || IsBadReadPtr((void*)0xA2D706, 6) || IsBadReadPtr((void*)0xA2D83D, 6) || IsBadReadPtr((void*)0xDE4F60, 8)) return;
    if (memcmp((void*)0xA2D65A, c, 5) || memcmp((void*)0xA1E73A, c, 5) || memcmp((void*)0xA2D706, a, 6) || memcmp((void*)0xA2D83D, b, 6) || *(float*)0xDE4F64 != 480.f || *(float*)0xDE4F60 != 230400.f) return;
    if (!patch(0xA2D65D, nop, 6) || !patch(0xA1E73D, nop, 6)) return;
    g_distOk = 1; for (int i = 1; i >= 0; i--) setDistance(i, GetPrivateProfileIntA("vsro", kDist[i].key, kDist[i].min, iniPath()));
}
static void paintPanel(IDirect3DTexture9 *tex) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), PANEL_W, -PANEL_H, 1, 32, BI_RGB } }; DWORD *px = NULL; D3DLOCKED_RECT r; char text[64];
    HDC dc = CreateCompatibleDC(NULL); HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&px, NULL, 0);
    if (bmp && px) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp), font = CreateFontA(-17, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI"), oldFont = SelectObject(dc, font);
        RECT all = { 0, 0, PANEL_W, PANEL_H }; HBRUSH q[4] = { CreateSolidBrush(RGB(24, 24, 24)), CreateSolidBrush(RGB(90, 90, 90)), CreateSolidBrush(RGB(118, 185, 0)), CreateSolidBrush(RGB(235, 235, 235)) };
        FillRect(dc, &all, q[0]); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(235, 235, 235));
        for (int i = 0; i < 2; i++) { int y = BAR_Y(i), x = BAR_X + (g_dist[i] - kDist[i].min) * (PANEL_W - 2 * BAR_X) / (DIST_MAX - kDist[i].min);
            RECT bar = { BAR_X, y - 2, PANEL_W - BAR_X, y + 2 }, left = { BAR_X, y - 2, x, y + 2 }, knob = { x - 6, y - 9, x + 6, y + 9 }, line = { BAR_X, y - 35, PANEL_W - BAR_X, y - 9 };
            FillRect(dc, &bar, q[1]); FillRect(dc, &left, q[2]); FillRect(dc, &knob, q[3]);
            DrawTextA(dc, kDist[i].text, -1, &line, DT_LEFT | DT_SINGLELINE); wsprintfA(text, "%d", g_dist[i]); DrawTextA(dc, text, -1, &line, DT_RIGHT | DT_SINGLELINE); }
        GdiFlush();
        if (SUCCEEDED(IDirect3DTexture9_LockRect(tex, 0, &r, NULL, 0))) {
            for (int y = 0; y < PANEL_H; y++) for (int i = 0; i < PANEL_W; i++) ((DWORD*)((BYTE*)r.pBits + y * r.Pitch))[i] = px[y * PANEL_W + i] | 0xFF000000u;
            IDirect3DTexture9_UnlockRect(tex, 0); }
        SelectObject(dc, oldFont); DeleteObject(font); SelectObject(dc, oldBmp); for (int i = 0; i < 4; i++) DeleteObject(q[i]); }
    if (bmp) DeleteObject(bmp);
    DeleteDC(dc);
}
// ---- Fade into the sky: Remix blends everything between two distances into the sky (rtx.viewDistance.* in rtx.conf). ----
// The two distances follow the draw distance, so objects are already invisible where the client starts and stops drawing them.
typedef struct { int type; void *next; unsigned long long version; } RemixInfo;
static int (WINAPI *g_setOption)(const char*, const char*);
static void startOptions(void) { // needs exposeRemixApi = True in .trex\bridge.conf; without it the values in rtx.conf stay as they are
    RemixInfo info = { 1, NULL, (6ULL << 16) | 5 }; void *api[64] = { 0 }; int (WINAPI *init)(const RemixInfo*, void*) = (void*)GetProcAddress(g_real, "remixapi_InitializeLibrary");
    if (init && !init(&info, api)) g_setOption = (int (WINAPI*)(const char*, const char*))api[10];
}
static float g_fadeMin = 1e9f;
static void keepFade(void) {
    static float sent; float v = g_distOk ? *VIEW_OBJ : 0.f; char a[32], b[32];
    if (!g_setOption || !(v >= 100.f && v <= 20000.f) || v == sent) return;
    sent = v; g_fadeMin = v * 0.5f; wsprintfA(a, "%d", (int)g_fadeMin); wsprintfA(b, "%d", (int)(v * 0.87f)); // buildings appear at about 0.88 of the distance
    g_setOption("rtx.viewDistance.distanceFadeMax", b); g_setOption("rtx.viewDistance.distanceFadeMin", a); g_setOption("rtx.viewDistance.distanceFadeMax", b);
}
static void drawPanel(IDirect3DDevice9 *d) {
    static IDirect3DTexture9 *tex; static int painted[2]; static const DWORD rs[COUNT(kRs)] = { 0, 0, D3DCMP_ALWAYS, 0, D3DBLEND_ONE, D3DBLEND_ZERO, D3DBLENDOP_ADD, 0, 0, D3DCMP_ALWAYS, 0xFFFFFFFF, D3DCULL_NONE, 0, 0, 0, 0xF, 0, 0 };
    static const DWORD ts[2][COUNT(kLts)] = { { D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, 0, 0 }, { D3DTOP_DISABLE, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_DISABLE, D3DTA_TEXTURE, D3DTA_CURRENT, 1, 0 } };
    static const DWORD ss[COUNT(kLss)] = { D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP, D3DTEXF_POINT, D3DTEXF_POINT, D3DTEXF_NONE };
    D3DSURFACE_DESC b; IDirect3DSurface9 *bb = NULL; RECT c; Label *l; int x0 = 24, y0;
    if (!g_menuOpen || !g_distOk || !g_onScreen || g_nlabels) return;
    if (!backBufferDesc(d, &b, &bb)) return;
    IDirect3DSurface9_Release(bb);
    y0 = (int)b.Height - PANEL_H - 24;
    if (!GetClientRect(g_wnd, &c) || c.right <= 0 || c.bottom <= 0) return;
    SetRect(&g_panel, MulDiv(x0, c.right, b.Width), MulDiv(y0, c.bottom, b.Height), MulDiv(x0 + PANEL_W, c.right, b.Width), MulDiv(y0 + PANEL_H, c.bottom, b.Height));
    if (g_drag) {
        int i = g_drag - 1, x = MulDiv(g_mx, b.Width, c.right) - x0; x = x < BAR_X ? BAR_X : x > PANEL_W - BAR_X ? PANEL_W - BAR_X : x;
        setDistance(i, kDist[i].min + ((x - BAR_X) * (DIST_MAX - kDist[i].min) / (PANEL_W - 2 * BAR_X) + 5) / 10 * 10);
        if (!g_mDown) { saveDistance(); g_drag = 0; } }
    if (!tex) { painted[0] = 0; if (FAILED(o.CreateTexture(d, PANEL_W, PANEL_H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, NULL))) { tex = NULL; return; } }
    if (memcmp(painted, g_dist, sizeof painted)) { paintPanel(tex); memcpy(painted, g_dist, sizeof painted); }
    if (!g_labels && !(g_labels = malloc(MAX_LABELS * sizeof *g_labels))) return;
    l = &g_labels[0]; memcpy(l->s.rs, rs, sizeof rs); memcpy(l->s.ts, ts, sizeof ts); memcpy(l->s.ss, ss, sizeof ss);
    l->s.tex = (IDirect3DBaseTexture9*)tex; IDirect3DBaseTexture9_AddRef(l->s.tex);
    l->type = D3DPT_TRIANGLEFAN; l->prims = 2; l->fvf = D3DFVF_XYZRHW | D3DFVF_TEX1; l->stride = 24;
    for (int i = 0; i < 4; i++) { float u = i == 1 || i == 2, w = i > 1, *v = (float*)(l->v + i * 24); v[0] = x0 + u * PANEL_W - 0.5f; v[1] = y0 + w * PANEL_H - 0.5f; v[2] = 0.f; v[3] = 1.f; v[4] = u; v[5] = w; }
    g_nlabels = 1; flushLabels(d);
}
static void planLights(void);
static HRESULT WINAPI hEndScene(IDirect3DDevice9 *d) { flushLabels(d); drawPanel(d); if (g_onScreen) { keepDistance(); keepFade(); planLights(); } return o.EndScene(d); }
static HRESULT WINAPI hReset(IDirect3DDevice9 *d, D3DPRESENT_PARAMETERS *p) {
    for (unsigned i = 0; i < g_nlabels; i++) if (g_labels[i].s.tex) IDirect3DBaseTexture9_Release(g_labels[i].s.tex);
    g_nlabels = 0; g_worldSent = 0; return o.Reset(d, p); }
static HRESULT WINAPI hSetRenderTarget(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s) { return setSceneTarget(d, i, s); }
// ---- Sun and moon: aim the game's directional light using the game's own day/night clock ----
// The client computes the sun as angle = 2*pi*(clock - 0.25) but lights the world from fixed directions.
// Addresses are for sro_client.exe 1.188 (no ASLR); the code bytes are checked before anything is read.
#define SKY_CLOCK 0x01103FF3u // sky object 0x1101950 + 0x26A3: 0 = midnight, 0.5 = noon
static const float *skyClock(void) {
    static int state; static const BYTE sig[] = { 0xD8, 0x86, 0xA3, 0x26, 0x00, 0x00, 0xD9, 0x9E, 0xA3, 0x26, 0x00, 0x00 };
    static const BYTE ctor[] = { 0xB9, 0x50, 0x19, 0x10, 0x01 };
    if (!state) state = (GetModuleHandleA(NULL) == (HMODULE)0x400000 && !IsBadReadPtr((void*)0xD768F0, 16) && !IsBadReadPtr((void*)0xA2D13C, 16) && !IsBadReadPtr((void*)SKY_CLOCK, 4)
        && !memcmp((void*)0xA2D13C, sig, sizeof sig) && !memcmp((void*)0xD768F0, ctor, sizeof ctor)) ? 1 : -1;
    return state == 1 ? (const float*)SKY_CLOCK : NULL;
}
// Rain (2) and snow (3) hide the sun. Changes slowly, like the client's own sky. 0 = clear, 1 = overcast.
static float cloudiness(void) {
    static float c; static DWORD last; DWORD now = GetTickCount(); int w; float step = (now - last) / 12000.f;
    if (!skyClock()) return 0.f;
    memcpy(&w, (void*)0x011047AC, 4); w = w == 2 || w == 3; // sky object + 0x2E5C
    if (!last || step > 1.f) step = last ? 1.f : 0.f;
    last = now; c = w ? fminf(1.f, c + step) : fmaxf(0.f, c - step);
    return floorf(c * 32.f + 0.5f) / 32.f;
}
static void aimLight(D3DLIGHT9 *l) {
    const float *clock = skyClock(); float t, a, y, k;
    if (l->Type != D3DLIGHT_DIRECTIONAL || !clock) return;
    memcpy(&t, clock, 4);
    if (!(t >= 0.f && t <= 1.f)) return;
    t = floorf(t * 1440.f) / 1440.f;                       // one step per game minute
    a = 6.2831853f * (t - 0.25f);                          // sun: up from 06:00 to 18:00
    if (sinf(a) < 0.f) {                                   // night: same path the client uses for its moon
        float m = t - 0.75f; if (m < 0.f) m += 1.f;
        l->Diffuse.r *= 0.12f; l->Diffuse.g *= 0.12f; l->Diffuse.b *= 0.12f; // moonlight is dimmer
        a = 6.2831853f * (0.25f + (m - 0.25f) * 1.2f);
    }
    y = sinf(a);
    k = y / 0.15f; k = k < 0.f ? 0.f : k > 1.f ? 1.f : k;  // fade near the horizon, so the sun/moon change is not a jump
    k *= 1.f - 0.93f * cloudiness();
    l->Diffuse.r *= k; l->Diffuse.g *= k; l->Diffuse.b *= k;
    if (y < 0.03f) y = 0.03f;
    l->Direction.x = -(cosf(a) < 0 ? -1.f : 1.f) * sqrtf(1.f - y * y); l->Direction.y = -y; l->Direction.z = 0.f;
}

// ---- Extra lights: street lamps, torches and fires, and the soft light of an overcast sky ----
// lamps.h lists the world models that carry a lamp or flame effect. When one is drawn its lights are remembered in map coordinates,
// so they stay lit after the lamp leaves the view. Remix reads the enabled lights at each draw and D3D9 allows eight at a time,
// so they are handed over in groups during the first draws of buildings and objects.
#define LAMP_RANGE 3500.f   // distance from the camera
#define LAMP_POWER 1100.f
#define FIRST_LIGHT 64      // light numbers the client does not use
#define PER_DRAW 7
typedef struct { float x, y, z; int kind; } Lamp;
static Lamp g_lamps[2048]; static unsigned g_nlamps, g_lampNext; static D3DLIGHT9 g_extra[160]; static unsigned g_nextra, g_sent; static float g_lampPower;

static int mapOrigin(float *o2, float *cam) { // the client moves its origin along with the player
    int bx, bz;
    if (!skyClock()) return 0;
    memcpy(cam, (void*)0x011039F6, 12); memcpy(&bx, (void*)0x01108260, 4); memcpy(&bz, (void*)0x01108264, 4); // sky object + 0x20A6, 0x6910, 0x6914
    o2[0] = (bx - floorf(cam[0] / 320.f)) * 320.f; o2[1] = (bz - floorf(cam[2] / 320.f)) * 320.f; return 1;
}
static void noteLamp(const LampMesh *m, const D3DMATRIX *w) {
    float org[2], cam[3];
    if (kLampLights[m->first].kind > 3 || !mapOrigin(org, cam)) return;
    for (unsigned i = 0; i < m->count; i++) { const LampLight *l = &kLampLights[m->first + i]; unsigned k; Lamp p;
        p.x = l->x * w->_11 + l->y * w->_21 + l->z * w->_31 + w->_41 + org[0]; p.y = l->x * w->_12 + l->y * w->_22 + l->z * w->_32 + w->_42; p.z = l->x * w->_13 + l->y * w->_23 + l->z * w->_33 + w->_43 + org[1]; p.kind = l->kind;
        for (k = 0; k < g_nlamps; k++) if (fabsf(g_lamps[k].x - p.x) < 3.f && fabsf(g_lamps[k].z - p.z) < 3.f && fabsf(g_lamps[k].y - p.y) < 3.f) break;
        if (k < g_nlamps) continue;
        if (g_nlamps < COUNT(g_lamps)) g_lamps[g_nlamps++] = p; else { g_lamps[g_lampNext] = p; g_lampNext = (g_lampNext + 1) % COUNT(g_lamps); } }
}
// ---- Effects that glow: magic, portals, sparks. Each additive particle is measured when it is drawn and gives light of its own colour. ----
#define MAX_GLOWS 24
#define GLOW_POWER 110.f // light range of a small glow such as an enchanted weapon; bigger effects grow slowly from there
#define GLOW_MAX 3600.f
#define GLOW_LARGE 60.f // a glow of this size surrounds something, so its light is placed around it instead of in the middle
#define GLOW_JOIN 25.f
typedef struct { float w, p[3], c[3], size, rank; } Glow; // sums, weighted with the emitted light
static Glow g_glows[128]; static unsigned g_nglows;
static struct { IDirect3DBaseTexture9 *tex; float c[3]; } g_texAvg[1024]; static unsigned g_ntexAvg;

static void unpack565(unsigned v, float *c) { c[0] = (v >> 11) / 31.f; c[1] = (v >> 5 & 63) / 63.f; c[2] = (v & 31) / 31.f; }
static const float *textureColor(IDirect3DBaseTexture9 *tex) { // average of colour * alpha
    static const float none[3]; D3DSURFACE_DESC q; D3DLOCKED_RECT r; DWORD level; float s[3] = { 0 }; unsigned n = 0, slot = (unsigned)((UINT_PTR)tex * 2654435761u) >> 22, dxt; IDirect3DTexture9 *t = (IDirect3DTexture9*)tex;
    while (g_texAvg[slot].tex && g_texAvg[slot].tex != tex) slot = (slot + 1) % COUNT(g_texAvg);
    if (g_texAvg[slot].tex) return g_texAvg[slot].c;
    if (g_ntexAvg >= COUNT(g_texAvg) * 3 / 4) return none;
    g_ntexAvg++; g_texAvg[slot].tex = tex; IDirect3DBaseTexture9_AddRef(tex); // keeps the pointer valid as a key
    if (IDirect3DBaseTexture9_GetType(tex) != D3DRTYPE_TEXTURE) return g_texAvg[slot].c;
    level = IDirect3DTexture9_GetLevelCount(t); level = level > 3 ? 2 : 0;
    if (FAILED(IDirect3DTexture9_GetLevelDesc(t, level, &q)) || FAILED(IDirect3DTexture9_LockRect(t, level, &r, NULL, D3DLOCK_READONLY))) return g_texAvg[slot].c;
    dxt = q.Format == D3DFMT_DXT1 ? 1 : q.Format == D3DFMT_DXT2 || q.Format == D3DFMT_DXT3 ? 3 : q.Format == D3DFMT_DXT4 || q.Format == D3DFMT_DXT5 ? 5 : 0;
    if (dxt) for (UINT y = 0; y < (q.Height + 3) / 4; y++) for (UINT x = 0; x < (q.Width + 3) / 4; x++) { const BYTE *b = (BYTE*)r.pBits + y * r.Pitch + x * (dxt == 1 ? 8 : 16); float a[16], c[4][3]; WORD e[2]; DWORD bits;
        for (int i = 0; i < 16; i++) a[i] = 1.f;
        if (dxt == 3) for (int i = 0; i < 16; i++) a[i] = (b[i / 2] >> (i & 1) * 4 & 15) / 15.f;
        if (dxt == 5) { unsigned long long k = 0; memcpy(&k, b + 2, 6); for (int i = 0; i < 16; i++) { int j = k >> i * 3 & 7, a0 = b[0], a1 = b[1]; a[i] = (j < 2 ? b[j] : a0 > a1 ? ((8 - j) * a0 + (j - 1) * a1) / 7 : j == 6 ? 0 : j == 7 ? 255 : ((6 - j) * a0 + (j - 1) * a1) / 5) / 255.f; } }
        if (dxt != 1) b += 8;
        memcpy(e, b, 4); memcpy(&bits, b + 4, 4); unpack565(e[0], c[0]); unpack565(e[1], c[1]);
        for (int i = 0; i < 3; i++) { int four = dxt != 1 || e[0] > e[1]; c[2][i] = four ? (2 * c[0][i] + c[1][i]) / 3 : (c[0][i] + c[1][i]) / 2; c[3][i] = four ? (c[0][i] + 2 * c[1][i]) / 3 : 0.f; }
        for (int i = 0; i < 16; i++, n++) for (int k = 0; k < 3; k++) s[k] += c[bits >> i * 2 & 3][k] * a[i]; }
    else if (q.Format == D3DFMT_A8R8G8B8 || q.Format == D3DFMT_X8R8G8B8) for (UINT y = 0; y < q.Height; y++) for (UINT x = 0; x < q.Width; x++, n++) { DWORD v = ((DWORD*)((BYTE*)r.pBits + y * r.Pitch))[x]; float a = q.Format == D3DFMT_A8R8G8B8 ? (v >> 24) / 255.f : 1.f;
        for (int k = 0; k < 3; k++) s[k] += (v >> (16 - k * 8) & 255) / 255.f * a; }
    IDirect3DTexture9_UnlockRect(t, level);
    for (int k = 0; k < 3 && n; k++) g_texAvg[slot].c[k] = s[k] / n;
    return g_texAvg[slot].c;
}
static void noteGlow(IDirect3DDevice9 *d, UINT first, UINT nv, UINT prims) {
    DWORD v = 0; IDirect3DVertexShader9 *vs = NULL; IDirect3DBaseTexture9 *tex = NULL; IDirect3DVertexBuffer9 *vb = NULL; UINT off, st; const BYTE *p; const float *tc; D3DMATRIX w; float org[2], cam[3]; UINT step = nv == prims * 2 ? 4 : nv;
    if (!g_onScreen || g_fvf != (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1) || nv < 3 || nv > 4096) return;
    o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &v); if (!v) return;
    o.GetRenderState(d, D3DRS_DESTBLEND, &v); if (v != D3DBLEND_ONE) return;
    o.GetRenderState(d, D3DRS_ZENABLE, &v); if (!v) return;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return; }
    o.GetTexture(d, 0, &tex); if (!tex) return;
    tc = textureColor(tex); IDirect3DBaseTexture9_Release(tex);
    if (tc[0] + tc[1] + tc[2] < 0.01f || !mapOrigin(org, cam)) return;
    o.GetTransform(d, D3DTS_WORLD, &w);
    if (FAILED(o.GetStreamSource(d, 0, &vb, &off, &st)) || !vb) return;
    if (st >= 24 && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, off + first * st, nv * st, (void**)&p, D3DLOCK_READONLY))) {
        for (UINT i = 0; i + step <= nv; i += step) { float c[3] = { 0 }, q[3], e[3] = { 0 }, lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f }, size, l; unsigned k;
            for (UINT j = 0; j < step; j++) { const float *x = (const float*)(p + (i + j) * st); DWORD col = *(const DWORD*)(x + 3); float a = (col >> 24) / 255.f / step;
                for (int g = 0; g < 3; g++) { c[g] += x[g] / step; lo[g] = fminf(lo[g], x[g]); hi[g] = fmaxf(hi[g], x[g]); e[g] += (col >> (16 - g * 8) & 255) / 255.f * a; } }
            size = 0.f; for (int g = 0; g < 3; g++) size += (hi[g] - lo[g]) * (hi[g] - lo[g]);
            size *= 0.5f; l = 0.f; for (int g = 0; g < 3; g++) { e[g] *= tc[g] * size; l = fmaxf(l, e[g]); }
            if (!(l > 0.02f && l < 1e7f)) continue;
            for (int g = 0; g < 3; g++) q[g] = c[0] * w.m[0][g] + c[1] * w.m[1][g] + c[2] * w.m[2][g] + w.m[3][g];
            for (k = 0; k < g_nlamps; k++) if (fabsf(g_lamps[k].x - org[0] - q[0]) < 40.f && fabsf(g_lamps[k].z - org[1] - q[2]) < 40.f && fabsf(g_lamps[k].y - q[1]) < 60.f) break;
            if (k < g_nlamps) continue; // the glow of a lamp or fire that already gives light
            for (k = 0; k < g_nglows; k++) { Glow *h = &g_glows[k]; float r = 0.f; for (int g = 0; g < 3; g++) { float t = h->p[g] / h->w - q[g]; r += t * t; } if (r < fmaxf(GLOW_JOIN * GLOW_JOIN, h->size * h->size * 0.5f)) break; }
            if (k == g_nglows) { if (k == COUNT(g_glows)) continue; memset(&g_glows[g_nglows++], 0, sizeof(Glow)); }
            g_glows[k].w += l; g_glows[k].size = fmaxf(g_glows[k].size, sqrtf(size)); for (int g = 0; g < 3; g++) { g_glows[k].p[g] += q[g] * l; g_glows[k].c[g] += e[g]; } }
        IDirect3DVertexBuffer9_Unlock(vb); }
    IDirect3DVertexBuffer9_Release(vb);
}
static void glowAt(const D3DMATRIX *w, float y, float size, float power) { // red light around a red egg
    Glow *h; if (!g_onScreen || g_nglows == COUNT(g_glows)) return;
    h = &g_glows[g_nglows++]; memset(h, 0, sizeof *h); h->w = power; h->size = size; h->c[0] = 1.f; h->c[1] = 0.10f; h->c[2] = 0.06f;
    for (int g = 0; g < 3; g++) h->p[g] = (y * w->m[1][g] + w->m[3][g]) * power;
}
static int cmpGlow(const void *a, const void *b) { float x = ((const Glow*)a)->rank, y = ((const Glow*)b)->rank; return x > y ? -1 : x < y; }
static void addGlows(const float *cam) {
    for (unsigned i = 0; i < g_nglows; i++) { Glow *h = &g_glows[i]; float r = 1.f; for (int g = 0; g < 3; g++) { h->p[g] /= h->w; r += (h->p[g] - cam[g]) * (h->p[g] - cam[g]); } h->rank = r > LAMP_RANGE * LAMP_RANGE ? 0.f : (h->w < 1.f ? h->w * h->w : powf(h->w, 0.72f)) / r; } // brightness as seen from the camera
    qsort(g_glows, g_nglows, sizeof *g_glows, cmpGlow);
    for (unsigned i = 0, left = MAX_GLOWS; i < g_nglows && g_glows[i].rank > 0.f; i++) { const Glow *h = &g_glows[i]; float m = fmaxf(h->c[0], fmaxf(h->c[1], h->c[2])), range = fminf(GLOW_MAX, GLOW_POWER * (h->w < 1.f ? h->w : powf(h->w, 0.36f))); unsigned parts = h->size > GLOW_LARGE ? 4 : 1;
        if (parts > left || g_nextra + parts > COUNT(g_extra)) break;
        left -= parts;
        for (unsigned k = 0; k < parts; k++) { D3DLIGHT9 *l = &g_extra[g_nextra++]; float r = parts > 1 ? h->size * 1.1f : 0.f; memset(l, 0, sizeof *l);
            l->Type = D3DLIGHT_POINT; l->Diffuse.r = h->c[0] / m; l->Diffuse.g = h->c[1] / m; l->Diffuse.b = h->c[2] / m; l->Attenuation0 = 1.f; l->Range = parts > 1 ? range * 0.5f : range;
            l->Position.x = h->p[0] + (k == 0 ? r : k == 1 ? -r : 0.f); l->Position.y = h->p[1]; l->Position.z = h->p[2] + (k == 2 ? r : k == 3 ? -r : 0.f); } }
    g_nglows = 0;
}
static int cmpNear(const void *a, const void *b) { float x = *(const float*)a, y = *(const float*)b; return x < y ? -1 : x > y; }
// Chooses the lights for the next frame.
static void planLights(void) {
    static const float color[4][3] = { { 1.f, 0.70f, 0.38f }, { 1.f, 0.52f, 0.22f }, { 1.f, 0.30f, 0.16f }, { 1.f, 0.52f, 0.20f } };
    static struct { float d; unsigned i; } near_[COUNT(g_lamps)]; unsigned n = 0; float org[2], cam[3], t, y, c;
    g_nextra = g_sent = 0; g_lampPower = 0.f;
    if (!mapOrigin(org, cam)) return;
    t = *skyClock(); y = sinf(6.2831853f * (t - 0.25f)); c = cloudiness();
    g_lampPower = (0.12f - y) / 0.2f; g_lampPower = g_lampPower < 0.f ? 0.f : g_lampPower > 1.f ? 1.f : floorf(g_lampPower * 16.f) / 16.f; // on around sunset
    if (c > 0.f) { float k = y > 0.f ? fminf(1.f, y / 0.15f) : 0.12f; // overcast: weak light from all sides instead of one sharp sun
        for (int i = 0; i < 5; i++) { D3DLIGHT9 *l = &g_extra[g_nextra++]; float a = i * 1.5707963f + 0.6f; memset(l, 0, sizeof *l); l->Type = D3DLIGHT_DIRECTIONAL;
            l->Diffuse.r = 0.050f * k * c; l->Diffuse.g = 0.054f * k * c; l->Diffuse.b = 0.060f * k * c; l->Direction.y = -1.f; if (i < 4) { l->Direction.x = cosf(a); l->Direction.z = sinf(a); } } }
    for (unsigned i = 0; i < g_nlamps; i++) { float dx = g_lamps[i].x - org[0] - cam[0], dy = g_lamps[i].y - cam[1], dz = g_lamps[i].z - org[1] - cam[2], d = dx * dx + dy * dy + dz * dz;
        if (d < LAMP_RANGE * LAMP_RANGE && (g_lampPower > 0.f || g_lamps[i].kind == 3)) { near_[n].d = d; near_[n++].i = i; } }
    qsort(near_, n, sizeof *near_, cmpNear);
    for (unsigned i = 0; i < n && g_nextra < COUNT(g_extra) - MAX_GLOWS; i++) { const Lamp *p = &g_lamps[near_[i].i]; D3DLIGHT9 *l = &g_extra[g_nextra++]; const float *q = color[p->kind]; memset(l, 0, sizeof *l);
        l->Type = D3DLIGHT_POINT; l->Diffuse.r = q[0]; l->Diffuse.g = q[1]; l->Diffuse.b = q[2]; l->Position.x = p->x - org[0]; l->Position.y = p->y; l->Position.z = p->z - org[1];
        l->Attenuation0 = 1.f; l->Range = LAMP_POWER * (p->kind == 3 ? 1.f : sqrtf(g_lampPower)); } // without falloff terms Remix takes the strength from the range alone
    addGlows(cam);
}
static unsigned lightsOn(IDirect3DDevice9 *d) {
    unsigned n = 0; IDirect3DVertexShader9 *vs = NULL;
    if (!g_onScreen || g_sent >= g_nextra) return 0;
    o.GetVertexShader(d, &vs); if (!vs) return 0; // never on the ground: Remix bakes its draws into a texture, lights included
    IDirect3DVertexShader9_Release(vs);
    for (; n < PER_DRAW && g_sent < g_nextra; n++) { o.SetLight(d, FIRST_LIGHT + n, &g_extra[g_sent++]); o.LightEnable(d, FIRST_LIGHT + n, TRUE); }
    return n;
}
static void lightsOff(IDirect3DDevice9 *d, unsigned n) { while (n--) o.LightEnable(d, FIRST_LIGHT + n, FALSE); }

static HRESULT WINAPI hSetLight(IDirect3DDevice9 *d, DWORD i, const D3DLIGHT9 *l) {
    if (l) { D3DLIGHT9 c = *l; aimLight(&c); return o.SetLight(d, i, &c); }
    return o.SetLight(d, i, l);
}
// ---- vSRO terrain compatibility ----
static struct { IDirect3DVertexDeclaration9 *src, *swapped; } g_decl[64]; static unsigned g_ndecl;

// Copy of a vertex layout with texcoord channels 0 and 1 exchanged.
static IDirect3DVertexDeclaration9 *swapDecl(IDirect3DDevice9 *d, IDirect3DVertexDeclaration9 *s) {
    for (unsigned i = 0; i < g_ndecl; i++) if (g_decl[i].src == s) return g_decl[i].swapped;
    if (g_ndecl == 64) return NULL;
    D3DVERTEXELEMENT9 e[MAXD3DDECLLENGTH + 1]; UINT n = MAXD3DDECLLENGTH + 1; IDirect3DVertexDeclaration9 *r = NULL; int found = 0;
    if (FAILED(IDirect3DVertexDeclaration9_GetDeclaration(s, e, &n))) return NULL;
    for (UINT i = 0; i < n && e[i].Stream != 0xFF; i++)
        if (e[i].Usage == D3DDECLUSAGE_TEXCOORD && e[i].UsageIndex < 2) { e[i].UsageIndex ^= 1; found++; }
    if (found != 2 || FAILED(o.CreateVertexDeclaration(d, e, &r))) r = NULL;
    IDirect3DVertexDeclaration9_AddRef(s); // keep the pointer valid as a cache key
    g_decl[g_ndecl].src = s; g_decl[g_ndecl++].swapped = r;
    return r;
}

typedef struct { IDirect3DVertexDeclaration9 *decl; IDirect3DBaseTexture9 *t0, *t1; DWORD ss[2][13]; DWORD ts[2][8]; D3DMATRIX m0, m1; } Saved;
static const D3DTEXTURESTAGESTATETYPE kTs[8] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS };

static int isOldShadowPass(IDirect3DDevice9 *d) {
    DWORD v = 0; IDirect3DVertexShader9 *vs = NULL;
    o.GetTextureStageState(d, 0, D3DTSS_COLOROP, &v); if (v != D3DTOP_ADD) return 0;
    o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &v); if (!v) return 0;
    o.GetRenderState(d, D3DRS_SRCBLEND, &v); if (v != D3DBLEND_ZERO) return 0;
    o.GetRenderState(d, D3DRS_DESTBLEND, &v); if (v != D3DBLEND_SRCCOLOR) return 0;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return 0; }
    return 1;
}

static int terrainBegin(IDirect3DDevice9 *d, Saved *s) {
    DWORD v[6] = {0}; IDirect3DVertexShader9 *vs = NULL; D3DSURFACE_DESC sd;
    // Signature: stage 0 passes the vertex colour through and takes only alpha from a mask, stage 1 modulates the ground image.
    o.GetTextureStageState(d, 0, D3DTSS_COLOROP, &v[0]); if (v[0] != D3DTOP_SELECTARG1) return 0;
    o.GetTextureStageState(d, 0, D3DTSS_COLORARG1, &v[1]); if (v[1] != D3DTA_CURRENT && v[1] != D3DTA_DIFFUSE) return 0;
    o.GetTextureStageState(d, 1, D3DTSS_COLOROP, &v[2]); if (v[2] != D3DTOP_MODULATE2X) return 0;
    o.GetTextureStageState(d, 0, D3DTSS_ALPHAOP, &v[3]); o.GetTextureStageState(d, 0, D3DTSS_ALPHAARG1, &v[4]); if (v[3] != D3DTOP_SELECTARG1 || v[4] != D3DTA_TEXTURE) return 0;
    o.GetTextureStageState(d, 1, D3DTSS_TEXCOORDINDEX, &v[5]); if (v[5] != 1) return 0;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return 0; }
    memset(s, 0, sizeof *s);
    o.GetTexture(d, 0, &s->t0); o.GetTexture(d, 1, &s->t1); o.GetVertexDeclaration(d, &s->decl);
    IDirect3DVertexDeclaration9 *nd = NULL;
    if (s->t0 && s->t1 && s->decl && IDirect3DBaseTexture9_GetType(s->t0) == D3DRTYPE_TEXTURE
        && SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9*)s->t0, 0, &sd)) && sd.Format == D3DFMT_A1R5G5B5) nd = swapDecl(d, s->decl);
    if (!nd) { if (s->t0) IDirect3DBaseTexture9_Release(s->t0); if (s->t1) IDirect3DBaseTexture9_Release(s->t1); if (s->decl) IDirect3DVertexDeclaration9_Release(s->decl); return 0; }
    for (int g = 0; g < 2; g++) {
        for (int i = 1; i < 13; i++) o.GetSamplerState(d, g, (D3DSAMPLERSTATETYPE)i, &s->ss[g][i]);
        for (int i = 0; i < 8; i++) o.GetTextureStageState(d, g, kTs[i], &s->ts[g][i]);
    }
    o.GetTransform(d, D3DTS_TEXTURE0, &s->m0); o.GetTransform(d, D3DTS_TEXTURE1, &s->m1);
    for (int g = 0; g < 2; g++) for (int i = 1; i < 13; i++) o.SetSamplerState(d, g, (D3DSAMPLERSTATETYPE)i, s->ss[1 - g][i]);
    static const DWORD n0[8] = { D3DTOP_MODULATE2X, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE, 0, 0 };
    static const DWORD n1[8] = { D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, 1, 0 };
    for (int i = 0; i < 8; i++) { o.SetTextureStageState(d, 0, kTs[i], i == 7 ? s->ts[1][7] : n0[i]); o.SetTextureStageState(d, 1, kTs[i], i == 7 ? s->ts[0][7] : n1[i]); }
    o.SetTransform(d, D3DTS_TEXTURE0, &s->m1); o.SetTransform(d, D3DTS_TEXTURE1, &s->m0);
    o.SetTexture(d, 0, s->t1); o.SetTexture(d, 1, s->t0); o.SetVertexDeclaration(d, nd);
    return 1;
}
static void terrainEnd(IDirect3DDevice9 *d, Saved *s) {
    o.SetVertexDeclaration(d, s->decl); o.SetTexture(d, 0, s->t0); o.SetTexture(d, 1, s->t1);
    o.SetTransform(d, D3DTS_TEXTURE0, &s->m0); o.SetTransform(d, D3DTS_TEXTURE1, &s->m1);
    for (int g = 0; g < 2; g++) {
        for (int i = 1; i < 13; i++) o.SetSamplerState(d, g, (D3DSAMPLERSTATETYPE)i, s->ss[g][i]);
        for (int i = 0; i < 8; i++) o.SetTextureStageState(d, g, kTs[i], s->ts[g][i]);
    }
    IDirect3DBaseTexture9_Release(s->t0); IDirect3DBaseTexture9_Release(s->t1); IDirect3DVertexDeclaration9_Release(s->decl);
}
#define COMPAT_DRAW(call) do { if (isOldShadowPass(d)) return D3D_OK; Saved s; int on = terrainBegin(d, &s); HRESULT hr = (call); if (on) terrainEnd(d, &s); return hr; } while (0)

static HRESULT WINAPI hDP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT start, UINT n) { if (holdLabel(d, t, start, n, NULL, 0)) return D3D_OK; COMPAT_DRAW(o.DrawPrimitive(d, t, start, n)); }
// ---- Normals, part 1: the client's vs_1_1 shaders bend a character's normals into its pose but cannot output them, ----
// so Remix would light every character with the normals of its rest pose. They also bake the old sunlight into the colour.
// Translate them to vs_3_0 on creation: output the posed normal in world space and take the direction out of the baked light.
#define VS_WORLD 200 // constants added for the translated shaders: the rows of the normal matrix, then the baked light amount
#define FLAT_LIGHT 0.25f // average of max(0, N.L)
static struct { IDirect3DVertexShader9 *vs, *plain; int shiny, moving; } g_vs[256]; static unsigned g_nvs; static float g_world[16]; static int g_moving; // the shader of this draw had a texture matrix
static DWORD g_tint; static int g_masked; static UINT g_glowFrom, g_glowTris; static IDirect3DVertexBuffer9 *g_window; // the current draw is a window that is lit: a copy just in front of it
static D3DMATRIX g_mat; static int g_bulb; // world matrix of the current draw; is it the glass of a lamp that is on?
static IDirect3DVertexShader9 *g_plain; static struct Mesh *g_mesh; static struct Buffer *g_meshBuf; // for the glow of enhanced items
static int g_shiny; // the current draw uses a shiny shader, see below

static unsigned regType(DWORD t) { return ((t >> 28) & 7) | ((t >> 8) & 0x18); }
#define REG(type, n) (0x80000000u | (((type) & 7) << 28) | (((type) & 0x18) << 8) | (n))
#define ALL_COMPONENTS (0xFu << 16)
#define NO_SWIZZLE (0xE4u << 16)
// Shiny shaders put a reflection image in texture slot 0 and the real texture in slot 1. Remix only uses slot 0, so *shiny swaps the coordinates
// here and drawShiny does the same with the textures.
// Returns a malloc'ed vs_3_0 program, or NULL when the shader is not one this code understands.
// Moving textures (fountains, flags): the client moves them with a 3x3 matrix in c23 of its shader. Remix reads texture coordinates
// again only when the corners of a mesh move, so on standing objects the texture stood still. Leave the matrix out of the shader
// (*moving) and hand it to Remix as a texture matrix, which it reads for every frame.
#define VS_UV 23
static DWORD *translateShader(const DWORD *in, int *shiny, int swap, int *moving) {
    enum { O_POS, O_COLOR0, O_COLOR1, O_FOG, O_NORMAL, O_TEX };
    static const BYTE outUsage[] = { D3DDECLUSAGE_POSITION, D3DDECLUSAGE_COLOR, D3DDECLUSAGE_COLOR, D3DDECLUSAGE_FOG, D3DDECLUSAGE_NORMAL, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD };
    static const BYTE outIndex[] = { 0, 0, 1, 0, 0, 0, 1, 2, 3 };
    DWORD *out, n = 0, i = 1, used = 1u << O_NORMAL; int lit = 0, hasNormal = 0; DWORD uv = ~0u, texSrc[4] = { 0 };
    if (in[0] != D3DVS_VERSION(1, 1)) return NULL;
    for (DWORD k = 1; ; k++) { if (k > 4096) return NULL; if (in[k] == D3DVS_END()) { i = k; break; } }
    if (!(out = malloc((i * 2 + 64) * sizeof *out))) return NULL;
    // which outputs are written?
    for (DWORD k = 1; k < i; ) {
        DWORD op = in[k] & 0xFFFF; if (op == D3DSIO_COMMENT) { k += 1 + ((in[k] >> 16) & 0x7FFF); continue; }
        k++; if (op == D3DSIO_DCL) { if ((in[k] & 31) == D3DDECLUSAGE_NORMAL) hasNormal = 1; if ((in[k] & 0xF001F) == D3DDECLUSAGE_TEXCOORD) uv = in[k + 1] & 0x7FF; k += 2; continue; }
        if (op == D3DSIO_DEF) { k += 5; continue; }
        if (k < i && in[k] & 0x80000000u) { unsigned t = regType(in[k]), r = in[k] & 0x7FF;
            if (t == D3DSPR_RASTOUT) { if (r > 1) goto fail; used |= 1u << (r ? O_FOG : O_POS); }
            if (t == D3DSPR_ATTROUT) { if (r > 1) goto fail; used |= 1u << (O_COLOR0 + r); }
            if (t == D3DSPR_TEXCRDOUT) { if (r > 3) goto fail; used |= 1u << (O_TEX + r); texSrc[r] = op == D3DSIO_MOV && regType(in[k + 1]) == D3DSPR_INPUT ? in[k + 1] & 0x7FF : ~1u; } }
        while (k < i && in[k] & 0x80000000u) k++;
    }
    if (!hasNormal) goto fail;
    *shiny = (used >> O_TEX & 3) == 3 && texSrc[0] != uv && texSrc[1] == uv; *moving = 0;
    out[n++] = D3DVS_VERSION(3, 0);
    for (unsigned u = 0; u < sizeof outUsage; u++) if (used >> u & 1) {
        out[n++] = D3DSIO_DCL | 2u << 24; out[n++] = 0x80000000u | outUsage[u] | (DWORD)(outIndex[u] ^ (*shiny && swap && (u == O_TEX || u == O_TEX + 1))) << 16; out[n++] = REG(D3DSPR_OUTPUT, u) | (u == O_FOG ? 1u << 16 : ALL_COMPONENTS); }
    for (DWORD k = 1; k < i; ) {
        DWORD op = in[k] & 0xFFFF, a[8], na = 0, len = 0, head;
        if (op == D3DSIO_COMMENT) { k += 1 + ((in[k] >> 16) & 0x7FFF); continue; }
        k++;
        if (op == D3DSIO_DCL) { out[n++] = op | 2u << 24; out[n++] = in[k]; out[n++] = in[k + 1]; k += 2; continue; }
        if (op == D3DSIO_DEF) { out[n++] = op | 5u << 24; memcpy(out + n, in + k, 20); n += 5; k += 5; continue; }
        if (op == D3DSIO_NOP) continue;
        while (k < i && in[k] & 0x80000000u) { if (na == 8) goto fail; a[na++] = in[k++]; }
        if (op == D3DSIO_DP3 && na == 3 && regType(a[2]) == D3DSPR_CONST && (a[2] & 0x7FF) == 9 && !(a[2] & D3DSHADER_ADDRMODE_RELATIVE)) { // N.L against the client's light in c9
            if (lit++) goto fail;
            out[n++] = D3DSIO_M3x3 | 3u << 24; out[n++] = REG(D3DSPR_OUTPUT, O_NORMAL) | 7u << 16; out[n++] = a[1]; out[n++] = REG(D3DSPR_CONST, VS_WORLD) | NO_SWIZZLE;
            out[n++] = D3DSIO_MOV | 2u << 24; out[n++] = a[0]; out[n++] = REG(D3DSPR_CONST, VS_WORLD + 3) | NO_SWIZZLE;
            continue; }
        if (op == D3DSIO_M3x3 && na == 3 && !*shiny && regType(a[0]) == D3DSPR_TEXCRDOUT && !(a[0] & 0x7FF) && regType(a[2]) == D3DSPR_CONST && (a[2] & 0x7FF) == VS_UV && !(a[2] & D3DSHADER_ADDRMODE_RELATIVE)) { op = D3DSIO_MOV; na = 2; *moving = 1; }
        head = n++;
        for (DWORD q = 0; q < na; q++) { DWORD t = a[q]; unsigned ty = regType(t), r = t & 0x7FF;
            if (!q) { DWORD m = t & 0x0FFF0000u; // destination: write mask and modifiers stay
                if (ty == D3DSPR_RASTOUT) t = REG(D3DSPR_OUTPUT, r ? O_FOG : O_POS) | (r ? 1u << 16 : m);
                else if (ty == D3DSPR_ATTROUT) t = REG(D3DSPR_OUTPUT, O_COLOR0 + r) | m;
                else if (ty == D3DSPR_TEXCRDOUT) t = REG(D3DSPR_OUTPUT, O_TEX + r) | m;
                else if (ty == D3DSPR_ADDR && op == D3DSIO_MOV) op = D3DSIO_MOVA; }
            out[n++] = t; len++;
            if (q && t & D3DSHADER_ADDRMODE_RELATIVE) { out[n++] = REG(D3DSPR_ADDR, 0); len++; } } // a0.x is explicit from vs_2_0 on
        out[head] = op | len << 24;
    }
    if (lit != 1) goto fail;
    out[n++] = D3DVS_END();
    return out;
fail:
    free(out); return NULL;
}
static HRESULT WINAPI hCreateVertexShader(IDirect3DDevice9 *d, const DWORD *code, IDirect3DVertexShader9 **out) {
    int shiny = 0, moving = 0; DWORD *t = code && out && g_nvs < COUNT(g_vs) ? translateShader(code, &shiny, 1, &moving) : NULL;
    if (t) { HRESULT hr = o.CreateVertexShader(d, t, out); free(t);
        if (SUCCEEDED(hr) && *out) { unsigned i = 0; while (i < g_nvs && g_vs[i].vs != *out) i++;
            if (i == g_nvs) { g_nvs++; g_vs[i].vs = *out; IDirect3DVertexShader9_AddRef(*out); }
            g_vs[i].shiny = shiny; g_vs[i].moving = moving; if (g_vs[i].plain) { IDirect3DVertexShader9_Release(g_vs[i].plain); g_vs[i].plain = NULL; }
            if (shiny && (t = translateShader(code, &shiny, 0, &moving))) { if (FAILED(o.CreateVertexShader(d, t, &g_vs[i].plain))) g_vs[i].plain = NULL; free(t); }
            return hr; } }
    return o.CreateVertexShader(d, code, out);
}
static void sendNormalMatrix(IDirect3DDevice9 *d, IDirect3DVertexShader9 *vs) {
    static unsigned last; D3DMATRIX w; float c[16];
    if (!(last < g_nvs && g_vs[last].vs == vs)) { unsigned i = 0; while (i < g_nvs && g_vs[i].vs != vs) i++; if (i == g_nvs) return; last = i; }
    g_shiny = g_vs[last].shiny; g_moving = g_vs[last].moving; g_plain = g_vs[last].plain;
    o.GetTransform(d, D3DTS_WORLD, &w); g_mat = w;
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) c[i * 4 + k] = w.m[k][i]; c[i * 4 + 3] = 0.f; }
    for (int i = 12; i < 16; i++) c[i] = FLAT_LIGHT;
    if (g_worldSent && !memcmp(c, g_world, sizeof c)) return;
    o.SetVertexShaderConstantF(d, VS_WORLD, c, 4); memcpy(g_world, c, sizeof c); g_worldSent = 1;
}
// ---- Layered walls: buildings stack alpha-tested meshes in exactly the same place (a wall with window holes, ----
// and the same triangles again with only the panes). A ray that passes through a transparent texel of one layer
// also skips the coplanar layer behind it, so walls vanish depending on which layer is hit first.
// Every mesh is compared once with the others in its vertex buffer; upper layers get a copy moved along the normals.
#define LAYER_GAP 0.15f
#define MAX_LAYER 4
typedef struct Mesh { struct Mesh *next; INT base; UINT min, nv, start, prims, ntri; int alpha, layer, builtLayer; unsigned long long *tri; IDirect3DVertexBuffer9 *copy, *glow; const LampMesh *lamp; } Mesh;
typedef struct Buffer { IDirect3DVertexBuffer9 *vb; UINT stride, normal; int usable, skinned; Mesh *meshes; } Buffer;
#define MAX_BUFFERS 16384 // table size, a power of two; at most three quarters are used
static Buffer *g_buf; static unsigned g_nbuf, g_purgeAt = 512;

static void freeBuffer(Buffer *b) {
    for (Mesh *m = b->meshes, *n; m; m = n) { n = m->next; if (m->copy) IDirect3DVertexBuffer9_Release(m->copy); if (m->glow) IDirect3DVertexBuffer9_Release(m->glow); free(m->tri); free(m); }
    IDirect3DVertexBuffer9_Release(b->vb);
}
static Buffer *bufferSlot(Buffer *table, IDirect3DVertexBuffer9 *vb) {
    unsigned i = (unsigned)((UINT_PTR)vb * 2654435761u) >> 18;
    while (table[i].vb && table[i].vb != vb) i = (i + 1) & (MAX_BUFFERS - 1);
    return &table[i];
}
static void purgeBuffers(void) { // drop buffers that only this file still holds on to
    Buffer *t = calloc(MAX_BUFFERS, sizeof *t); if (!t) return;
    g_nbuf = 0;
    for (unsigned i = 0; i < MAX_BUFFERS; i++) if (g_buf[i].vb) {
        IDirect3DVertexBuffer9_AddRef(g_buf[i].vb);
        if (IDirect3DVertexBuffer9_Release(g_buf[i].vb) == 1) freeBuffer(&g_buf[i]); else { *bufferSlot(t, g_buf[i].vb) = g_buf[i]; g_nbuf++; }
    }
    free(g_buf); g_buf = t; g_purgeAt = g_nbuf + 512;
}
static Buffer *findBuffer(IDirect3DDevice9 *d, IDirect3DVertexBuffer9 *vb, UINT stride) {
    Buffer *b; D3DVERTEXBUFFER_DESC vd; IDirect3DVertexDeclaration9 *q = NULL; D3DVERTEXELEMENT9 e[MAXD3DDECLLENGTH + 1]; UINT n = MAXD3DDECLLENGTH + 1; int pos = 0, nrm = 0, skin = 0;
    if (!g_buf && !(g_buf = calloc(MAX_BUFFERS, sizeof *g_buf))) return NULL;
    b = bufferSlot(g_buf, vb); if (b->vb) return b;
    if (g_nbuf >= g_purgeAt) { purgeBuffers(); b = bufferSlot(g_buf, vb); }
    if (g_nbuf >= MAX_BUFFERS / 4 * 3) return NULL;
    memset(b, 0, sizeof *b); b->vb = vb; b->stride = stride;
    if (SUCCEEDED(o.GetVertexDeclaration(d, &q)) && q) {
        if (SUCCEEDED(IDirect3DVertexDeclaration9_GetDeclaration(q, e, &n))) for (UINT i = 0; i < n && e[i].Stream != 0xFF; i++) if (!e[i].Stream) {
            if (e[i].Usage == D3DDECLUSAGE_POSITION && !e[i].Offset && e[i].Type == D3DDECLTYPE_FLOAT3) pos = 1;
            if (e[i].Usage == D3DDECLUSAGE_NORMAL && !e[i].UsageIndex && e[i].Type == D3DDECLTYPE_FLOAT3) { nrm = 1; b->normal = e[i].Offset; }
            if (e[i].Usage == D3DDECLUSAGE_BLENDWEIGHT || e[i].Usage == D3DDECLUSAGE_BLENDINDICES) skin = 1; }
        IDirect3DVertexDeclaration9_Release(q); }
    b->skinned = skin; b->usable = pos && nrm && SUCCEEDED(IDirect3DVertexBuffer9_GetDesc(vb, &vd)) && !(vd.Usage & D3DUSAGE_DYNAMIC);
    IDirect3DVertexBuffer9_AddRef(vb); g_nbuf++;
    return b;
}
static int cmp64(const void *a, const void *b) { unsigned long long x = *(const unsigned long long*)a, y = *(const unsigned long long*)b; return x < y ? -1 : x > y; }
static unsigned long long mix(unsigned long long h) { h ^= h >> 33; h *= 0xff51afd7ed558ccdULL; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ULL; return h ^ (h >> 33); }
static unsigned long long pointKey(const float *p) { unsigned long long h = 0; for (int i = 0; i < 3; i++) h = mix(h * 31 + (unsigned long long)(long long)floorf(p[i] * 64.f + 0.5f)); return h; }

// One order-independent key per triangle, sorted.
static void loadTriangles(IDirect3DDevice9 *d, Buffer *b, Mesh *m) {
    IDirect3DIndexBuffer9 *ib = NULL; D3DINDEXBUFFER_DESC id; const BYTE *v; const WORD *x;
    if (FAILED(o.GetIndices(d, &ib)) || !ib) return;
    if (SUCCEEDED(IDirect3DIndexBuffer9_GetDesc(ib, &id)) && id.Format == D3DFMT_INDEX16
        && SUCCEEDED(IDirect3DVertexBuffer9_Lock(b->vb, (m->base + m->min) * b->stride, m->nv * b->stride, (void**)&v, D3DLOCK_READONLY))) {
        if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, m->start * 2, m->prims * 6, (void**)&x, D3DLOCK_READONLY))) {
            if ((m->tri = malloc(m->prims * sizeof *m->tri))) {
                for (UINT i = 0; i < m->prims; i++) { unsigned long long h = 0; int ok = 1;
                    for (int c = 0; c < 3; c++) { UINT k = x[i * 3 + c] - m->min; if (k >= m->nv) { ok = 0; break; } h += pointKey((const float*)(v + k * b->stride)); }
                    if (ok) m->tri[m->ntri++] = h; }
                qsort(m->tri, m->ntri, sizeof *m->tri, cmp64); }
            IDirect3DIndexBuffer9_Unlock(ib); }
        IDirect3DVertexBuffer9_Unlock(b->vb); }
    IDirect3DIndexBuffer9_Release(ib);
}
static int sharesTriangles(const Mesh *a, const Mesh *b) { // at least a quarter of the smaller mesh
    UINT i = 0, j = 0, same = 0, small = a->ntri < b->ntri ? a->ntri : b->ntri;
    while (i < a->ntri && j < b->ntri) { if (a->tri[i] == b->tri[j]) { same++; i++; j++; } else if (a->tri[i] < b->tri[j]) i++; else j++; }
    return small && same * 4 >= small;
}
static void movedCopy(IDirect3DDevice9 *d, Buffer *b, Mesh *m, int layer, IDirect3DVertexBuffer9 **out) {
    const BYTE *v; BYTE *w; IDirect3DVertexBuffer9 *c = NULL;
    if (*out) { IDirect3DVertexBuffer9_Release(*out); *out = NULL; }
    if (FAILED(o.CreateVertexBuffer(d, m->nv * b->stride, 0, 0, D3DPOOL_MANAGED, &c, NULL)) || !c) return;
    if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(b->vb, (m->base + m->min) * b->stride, m->nv * b->stride, (void**)&v, D3DLOCK_READONLY))) {
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(c, 0, 0, (void**)&w, 0))) {
            memcpy(w, v, m->nv * b->stride);
            for (UINT i = 0; i < m->nv; i++, w += b->stride) for (int k = 0; k < 3; k++) ((float*)w)[k] += LAYER_GAP * layer * ((float*)(w + b->normal))[k];
            IDirect3DVertexBuffer9_Unlock(c); *out = c; c = NULL; }
        IDirect3DVertexBuffer9_Unlock(b->vb); }
    if (c) IDirect3DVertexBuffer9_Release(c);
}
// ---- Normals, part 2: smooth every edge where the normals differ by less than 60 degrees. ----
// Vertices at the same place are averaged, weighted by the size and corner angle of their triangles. Normals that are already shared stay as they are.
#define SMOOTH_COS 0.5f
typedef struct { unsigned long long key; UINT v; } Corner;
static int cmpCorner(const void *a, const void *b) { const Corner *x = a, *y = b; return x->key != y->key ? (x->key < y->key ? -1 : 1) : x->v < y->v ? -1 : x->v > y->v; }
static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
// Leaves: the client's trees have every normal pointing straight up, which suited its flat lighting. With path tracing they would only react to
// light from above, so let them point away from the middle of the crown. Grass is low and keeps the normals of the ground it stands on.
static int foliageNormals(const BYTE *v, UINT st, UINT nrm, UINT nv, const WORD *x, UINT min, UINT prims, float (*r)[3]) {
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f }, c[3], flat = 0.f, all = 0.f, w, h; UINT up = 0;
    for (UINT i = 0; i < nv; i++) { const float *p = (const float*)(v + i * st), *n = (const float*)(v + i * st + nrm); if (n[1] > 0.98f) up++; for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], p[k]); hi[k] = fmaxf(hi[k], p[k]); } }
    w = fmaxf(hi[0] - lo[0], hi[2] - lo[2]); h = hi[1] - lo[1];
    if (nv < 12 || up * 10 < nv * 9 || h < 12.f || w > h * 5.f) return 0;
    for (UINT i = 0; i < prims; i++) { UINT a = x[i * 3] - min, b = x[i * 3 + 1] - min, q = x[i * 3 + 2] - min; const float *A, *B, *C; float e[3], f[3], n[3];
        if (a >= nv || b >= nv || q >= nv) continue;
        A = (const float*)(v + a * st); B = (const float*)(v + b * st); C = (const float*)(v + q * st);
        for (int k = 0; k < 3; k++) { e[k] = B[k] - A[k]; f[k] = C[k] - A[k]; }
        n[0] = e[1] * f[2] - e[2] * f[1]; n[1] = e[2] * f[0] - e[0] * f[2]; n[2] = e[0] * f[1] - e[1] * f[0]; flat += fabsf(n[1]); all += sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]); }
    if (!(all > 0.f) || flat > all * 0.75f) return 0; // lies flat: a floor or a sign, the normals are right
    for (int k = 0; k < 3; k++) c[k] = (lo[k] + hi[k]) * 0.5f;
    c[1] -= h * 0.2f;
    for (UINT i = 0; i < nv; i++) { const float *p = (const float*)(v + i * st); float q[3] = { (p[0] - c[0]) / w, (p[1] - c[1]) / h, (p[2] - c[2]) / w }, l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) + 1e-6f;
        for (int k = 0; k < 3; k++) q[k] /= l;
        // half outward, half up, and a little different for every leaf: real leaves face many ways, which softens the light
        for (int k = 0; k < 3; k++) q[k] = q[k] * 0.55f + (float)((int)(pointKey(p) >> (k * 12) & 1023) - 512) * (0.2f / 512.f);
        q[1] += 0.55f; l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) + 1e-6f; for (int k = 0; k < 3; k++) r[i][k] = q[k] / l; }
    return 1;
}
static void smoothMesh(IDirect3DDevice9 *d, Buffer *b, Mesh *m) {
    IDirect3DIndexBuffer9 *ib = NULL; D3DINDEXBUFFER_DESC id; const WORD *x; void *p; UINT st = b->stride, off = (m->base + m->min) * st, size = m->nv * st; int changed = 0;
    BYTE *v = malloc(size); float *w = calloc(m->nv, sizeof *w), (*r)[3] = malloc(m->nv * sizeof *r); Corner *c = malloc(m->nv * sizeof *c);
    if (!v || !w || !r || !c || FAILED(o.GetIndices(d, &ib)) || !ib) goto done;
    if (FAILED(IDirect3DIndexBuffer9_GetDesc(ib, &id)) || id.Format != D3DFMT_INDEX16 || FAILED(IDirect3DVertexBuffer9_Lock(b->vb, off, size, &p, D3DLOCK_READONLY))) goto done;
    memcpy(v, p, size); IDirect3DVertexBuffer9_Unlock(b->vb);
#define POS(i) ((const float*)(v + (i) * st))
#define NRM(i) ((float*)(v + (i) * st + b->normal))
    if (FAILED(IDirect3DIndexBuffer9_Lock(ib, m->start * 2, m->prims * 6, &p, D3DLOCK_READONLY))) goto done;
    x = p;
    if (m->alpha && !b->skinned && foliageNormals(v, st, b->normal, m->nv, x, m->min, m->prims, r)) { IDirect3DIndexBuffer9_Unlock(ib); changed = 1; goto write; }
    for (UINT i = 0; i < m->prims; i++) { UINT k[3]; float e[3][3], len[3], n[3], area; int ok = 1;
        for (int q = 0; q < 3; q++) { k[q] = x[i * 3 + q] - m->min; if (k[q] >= m->nv) ok = 0; }
        if (!ok) continue;
        for (int q = 0; q < 3; q++) { for (int a = 0; a < 3; a++) e[q][a] = POS(k[(q + 1) % 3])[a] - POS(k[q])[a]; len[q] = sqrtf(dot3(e[q], e[q])); }
        n[0] = e[0][1] * e[1][2] - e[0][2] * e[1][1]; n[1] = e[0][2] * e[1][0] - e[0][0] * e[1][2]; n[2] = e[0][0] * e[1][1] - e[0][1] * e[1][0]; area = sqrtf(dot3(n, n));
        for (int q = 0; q < 3; q++) { float l = len[q] * len[(q + 2) % 3], co; if (l <= 0.f) continue; co = -dot3(e[q], e[(q + 2) % 3]) / l; w[k[q]] += area * acosf(co < -1.f ? -1.f : co > 1.f ? 1.f : co); } }
    IDirect3DIndexBuffer9_Unlock(ib);
    for (UINT i = 0; i < m->nv; i++) { c[i].key = pointKey(POS(i)); c[i].v = i; memcpy(r[i], NRM(i), 12); }
    qsort(c, m->nv, sizeof *c, cmpCorner);
    for (UINT i = 0, j; i < m->nv; i = j) {
        for (j = i + 1; j < m->nv && c[j].key == c[i].key; j++) {}
        if (j - i < 2 || j - i > 256) continue;
        for (UINT g = i; g < j; g++) { const float *a = NRM(c[g].v); float s[3] = { 0 }, l;
            for (UINT h = i; h < j; h++) { const float *t = NRM(c[h].v); if (dot3(a, t) > SMOOTH_COS) for (int q = 0; q < 3; q++) s[q] += t[q] * w[c[h].v]; }
            l = sqrtf(dot3(s, s)); if (!(l > 0.f)) continue;
            for (int q = 0; q < 3; q++) r[c[g].v][q] = s[q] / l;
            if (dot3(r[c[g].v], a) < 0.9998f) changed = 1; } }
write:
    if (changed) { for (UINT i = 0; i < m->nv; i++) memcpy(NRM(i), r[i], 12);
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(b->vb, off, size, &p, 0))) { memcpy(p, v, size); IDirect3DVertexBuffer9_Unlock(b->vb); } }
done:
    if (ib) IDirect3DIndexBuffer9_Release(ib);
    free(v); free(w); free(r); free(c);
}
static const LampMesh *findLamp(Buffer *b, const Mesh *m) {
    const BYTE *v; unsigned h = 2166136261u; int any = 0;
    for (unsigned i = 0; i < COUNT(kLampMeshes); i++) if (kLampMeshes[i].verts == m->nv && kLampMeshes[i].tris == m->prims) any = 1;
    if (!any || FAILED(IDirect3DVertexBuffer9_Lock(b->vb, (m->base + m->min) * b->stride, m->nv * b->stride, (void**)&v, D3DLOCK_READONLY))) return NULL;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 12; i++) h = (h ^ v[k * (m->nv - 1) * b->stride + i]) * 16777619u;
    IDirect3DVertexBuffer9_Unlock(b->vb);
    for (unsigned i = 0; i < COUNT(kLampMeshes); i++) if (kLampMeshes[i].hash == h && kLampMeshes[i].verts == m->nv && kLampMeshes[i].tris == m->prims) return &kLampMeshes[i];
    return NULL;
}
// The moved copy to draw instead of this mesh, or NULL to draw it as it is.
static Mesh *upperLayer(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT base, UINT min, UINT nv, UINT start, UINT prims, UINT *stride) {
    IDirect3DVertexShader9 *vs = NULL; IDirect3DVertexBuffer9 *vb = NULL; UINT offset = 0; DWORD v = 0; Buffer *b; Mesh *m;
    o.GetVertexShader(d, &vs); if (!vs) return NULL;
    sendNormalMatrix(d, vs);
    IDirect3DVertexShader9_Release(vs);
    if (!g_onScreen || t != D3DPT_TRIANGLELIST || !nv) return NULL;
    if (FAILED(o.GetStreamSource(d, 0, &vb, &offset, stride)) || !vb) return NULL;
    b = offset ? NULL : findBuffer(d, vb, *stride); IDirect3DVertexBuffer9_Release(vb);
    if (!b || !b->usable || b->stride != *stride) return NULL;
    for (m = b->meshes; m; m = m->next) if (m->start == start && m->base == base && m->prims == prims) break;
    if (!m) {
        if (!(m = calloc(1, sizeof *m))) return NULL;
        m->base = base; m->min = min; m->nv = nv; m->start = start; m->prims = prims;
        o.GetRenderState(d, D3DRS_ALPHATESTENABLE, &v); m->alpha = v != 0;
        m->lamp = findLamp(b, m); smoothMesh(d, b, m);
        if (!b->skinned) loadTriangles(d, b, m);
        for (Mesh *q = b->meshes; q; q = q->next) if ((m->alpha || q->alpha) && sharesTriangles(m, q)) {
            Mesh *up = q->alpha && !m->alpha ? q : m, *low = up == m ? q : m; // cut-outs go over solid walls, else the later draw goes on top
            if (up->layer <= low->layer) up->layer = low->layer + 1 < MAX_LAYER ? low->layer + 1 : MAX_LAYER; }
        m->next = b->meshes; b->meshes = m;
    }
    g_mesh = m; g_meshBuf = b;
    if (m->lamp) { if (m->lamp->count) noteLamp(m->lamp, &g_mat); else g_bulb = g_lampPower > 0.f; }
    if (m->layer != m->builtLayer) { m->builtLayer = m->layer; movedCopy(d, b, m, m->layer, &m->copy); if (m->glow) { IDirect3DVertexBuffer9_Release(m->glow); m->glow = NULL; } }
    if (m->lamp && m->lamp->count && (kLampLights[m->lamp->first].kind > 4 || (kLampLights[m->lamp->first].kind == 4 && g_lampPower > 0.f))) { const LampLight *l = &kLampLights[m->lamp->first]; float p = g_lampPower * 255.f;
        g_tint = l->kind == 4 ? D3DCOLOR_XRGB((int)p, (int)(p * 0.78f), (int)(p * 0.48f)) : l->kind == 5 ? D3DCOLOR_XRGB(22, 60, 115) : D3DCOLOR_XRGB(190, 60, 60);
        if (l->kind == 6) glowAt(&g_mat, l->z, l->z * 0.25f, l->z * 6.f);
        g_masked = l->kind == 4; // the alpha of a window texture marks the glass
        g_glowFrom = l->kind == 6 ? (UINT)l->x : 0; g_glowTris = l->kind == 6 ? (UINT)l->y : prims;
        if (!m->glow) movedCopy(d, b, m, m->layer + 1, &m->glow); g_window = m->glow; }
    return m->copy ? m : NULL;
}
// Items enhanced to +3 and up: the client adds a moving vein texture (slot 0, coloured by the texture factor) to the item. Drawn here as a glowing copy in front.
static void drawVeins(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT m, UINT nv, UINT start, UINT n) {
    static const struct { D3DRENDERSTATETYPE type; DWORD value; } k[] = { { D3DRS_ALPHABLENDENABLE, TRUE }, { D3DRS_SRCBLEND, D3DBLEND_ONE }, { D3DRS_DESTBLEND, D3DBLEND_ONE }, { D3DRS_ZWRITEENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE } };
    DWORD old[COUNT(k)], op; IDirect3DVertexShader9 *vs = NULL; IDirect3DVertexBuffer9 *vb = NULL; UINT off = 0, st = 0;
    if (!g_plain || !g_mesh) return;
    if (!g_mesh->glow) movedCopy(d, g_meshBuf, g_mesh, g_mesh->layer + 1, &g_mesh->glow);
    if (!g_mesh->glow) return;
    o.GetVertexShader(d, &vs); o.GetStreamSource(d, 0, &vb, &off, &st); o.GetTextureStageState(d, 1, D3DTSS_COLOROP, &op);
    for (unsigned i = 0; i < COUNT(k); i++) { o.GetRenderState(d, k[i].type, &old[i]); o.SetRenderState(d, k[i].type, k[i].value); }
    o.SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_MODULATE4X); // twice the client's 2X, to stand out in a bright scene
    o.SetTextureStageState(d, 1, D3DTSS_COLOROP, D3DTOP_DISABLE); o.SetVertexShader(d, g_plain); o.SetStreamSource(d, 0, g_mesh->glow, 0, st);
    o.DrawIndexedPrimitive(d, t, -(INT)m, m, nv, start, n);
    o.SetStreamSource(d, 0, vb, off, st); o.SetVertexShader(d, vs); o.SetTextureStageState(d, 1, D3DTSS_COLOROP, op); o.SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
    for (unsigned i = 0; i < COUNT(k); i++) o.SetRenderState(d, k[i].type, old[i]);
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (vb) IDirect3DVertexBuffer9_Release(vb);
}
static HRESULT drawShiny(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT b, UINT m, UINT nv, UINT start, UINT n) {
    static const struct { DWORD stage; D3DTEXTURESTAGESTATETYPE type; DWORD value; } k[] = { { 0, D3DTSS_COLOROP, D3DTOP_MODULATE2X }, { 0, D3DTSS_COLORARG1, D3DTA_TEXTURE }, { 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE },
        { 1, D3DTSS_COLOROP, D3DTOP_DISABLE }, { 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE } };
    DWORD old[COUNT(k)]; IDirect3DBaseTexture9 *t0 = NULL, *t1 = NULL; HRESULT hr;
    o.GetTexture(d, 0, &t0); o.GetTexture(d, 1, &t1);
    for (unsigned i = 0; i < COUNT(k); i++) { o.GetTextureStageState(d, k[i].stage, k[i].type, &old[i]); if (t1) o.SetTextureStageState(d, k[i].stage, k[i].type, k[i].value); }
    if (t1) o.SetTexture(d, 0, t1);
    hr = o.DrawIndexedPrimitive(d, t, b, m, nv, start, n);
    if (t1) { for (unsigned i = 0; i < COUNT(k); i++) o.SetTextureStageState(d, k[i].stage, k[i].type, old[i]); o.SetTexture(d, 0, t0); IDirect3DBaseTexture9_Release(t1); }
    if (t0 && t1 && old[3] == D3DTOP_ADD) drawVeins(d, t, m, nv, start, n);
    if (t0) IDirect3DBaseTexture9_Release(t0);
    return hr;
}
// Lamp glass that is on: additive, which Remix shows as glowing and which does not block the light inside.
static HRESULT drawBulb(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT b, UINT m, UINT nv, UINT start, UINT n) {
    static const struct { D3DRENDERSTATETYPE type; DWORD value; } k[] = { { D3DRS_ALPHABLENDENABLE, TRUE }, { D3DRS_SRCBLEND, D3DBLEND_ONE }, { D3DRS_DESTBLEND, D3DBLEND_ONE }, { D3DRS_ZWRITEENABLE, FALSE } };
    DWORD old[COUNT(k)]; HRESULT hr;
    for (unsigned i = 0; i < COUNT(k); i++) { o.GetRenderState(d, k[i].type, &old[i]); o.SetRenderState(d, k[i].type, k[i].value); }
    hr = o.DrawIndexedPrimitive(d, t, b, m, nv, start, n);
    for (unsigned i = 0; i < COUNT(k); i++) o.SetRenderState(d, k[i].type, old[i]);
    return hr;
}
// Many panes are painted blue, which turns green in warm light. This makes a grey copy of a window texture with a glass mask (DXT3);
// textures without a mask, such as stained glass, keep their colours. Only the two end colours of each 4x4 block have to change.
static WORD grey565(WORD v) { float c[3], l; unpack565(v, c); l = 0.5f * fmaxf(c[0], fmaxf(c[1], c[2])) + (c[0] + c[1] + c[2]) / 6.f; return (WORD)((int)(l * 31.f + 0.5f) << 11 | (int)(l * 63.f + 0.5f) << 5 | (int)(l * 31.f + 0.5f)); }
static IDirect3DTexture9 *greyWindow(IDirect3DDevice9 *d, IDirect3DBaseTexture9 *tex) {
    static struct { IDirect3DBaseTexture9 *tex; IDirect3DTexture9 *grey; } made[256]; static unsigned n; unsigned k; D3DSURFACE_DESC q; D3DLOCKED_RECT a, b; IDirect3DTexture9 *t = (IDirect3DTexture9*)tex, *r = NULL; int levels;
    for (k = 0; k < n; k++) if (made[k].tex == tex) return made[k].grey;
    if (n == COUNT(made)) return NULL;
    if (IDirect3DBaseTexture9_GetType(tex) == D3DRTYPE_TEXTURE && SUCCEEDED(IDirect3DTexture9_GetLevelDesc(t, 0, &q)) && q.Format == D3DFMT_DXT3) {
        levels = IDirect3DTexture9_GetLevelCount(t);
        if (FAILED(o.CreateTexture(d, q.Width, q.Height, levels, 0, D3DFMT_DXT3, D3DPOOL_MANAGED, &r, NULL))) r = NULL;
        for (int l = 0; r && l < levels; l++) { int ok = 0;
            if (SUCCEEDED(IDirect3DTexture9_GetLevelDesc(t, l, &q)) && SUCCEEDED(IDirect3DTexture9_LockRect(t, l, &a, NULL, D3DLOCK_READONLY))) {
                if (SUCCEEDED(IDirect3DTexture9_LockRect(r, l, &b, NULL, 0))) { UINT w = (q.Width + 3) / 4 * 16;
                    for (UINT y = 0; y < (q.Height + 3) / 4; y++) { BYTE *p = (BYTE*)b.pBits + y * b.Pitch; memcpy(p, (BYTE*)a.pBits + y * a.Pitch, w);
                        for (UINT x = 8; x < w; x += 16) { WORD e[2]; memcpy(e, p + x, 4); e[0] = grey565(e[0]); e[1] = grey565(e[1]); memcpy(p + x, e, 4); } }
                    IDirect3DTexture9_UnlockRect(r, l); ok = 1; }
                IDirect3DTexture9_UnlockRect(t, l); }
            if (!ok) { IDirect3DTexture9_Release(r); r = NULL; } } }
    IDirect3DBaseTexture9_AddRef(tex); made[n].tex = tex; made[n++].grey = r;
    return r;
}
// The light of a window: the same picture again, additive and tinted, just in front of it.
static void drawWindow(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT m, UINT nv, UINT start) {
    static const struct { D3DRENDERSTATETYPE type; DWORD value; } k[] = { { D3DRS_ALPHABLENDENABLE, TRUE }, { D3DRS_SRCBLEND, D3DBLEND_ONE }, { D3DRS_DESTBLEND, D3DBLEND_ONE }, { D3DRS_ZWRITEENABLE, FALSE }, { D3DRS_TEXTUREFACTOR, 0 } };
    static const D3DTEXTURESTAGESTATETYPE ts[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1 }; static const DWORD tv[] = { D3DTOP_MODULATE4X, D3DTA_TEXTURE, D3DTA_TFACTOR, D3DTOP_SELECTARG1, D3DTA_TEXTURE };
    DWORD old[COUNT(k)], ot[COUNT(ts)]; IDirect3DVertexBuffer9 *vb = NULL; UINT off = 0, st = 0;
    IDirect3DBaseTexture9 *t0 = NULL; IDirect3DTexture9 *grey = NULL;
    if (g_masked) { o.GetTexture(d, 0, &t0); if (t0 && (grey = greyWindow(d, t0))) { float p = g_lampPower * 255.f; o.SetTexture(d, 0, (IDirect3DBaseTexture9*)grey); g_tint = D3DCOLOR_XRGB((int)p, (int)(p * 0.62f), (int)(p * 0.26f)); } }
    o.GetStreamSource(d, 0, &vb, &off, &st);
    for (unsigned i = 0; i < COUNT(k); i++) { o.GetRenderState(d, k[i].type, &old[i]); o.SetRenderState(d, k[i].type, i == 4 ? g_tint : i == 1 && g_masked ? D3DBLEND_SRCALPHA : k[i].value); }
    for (unsigned i = 0; i < COUNT(ts); i++) { o.GetTextureStageState(d, 0, ts[i], &ot[i]); o.SetTextureStageState(d, 0, ts[i], tv[i]); }
    o.SetStreamSource(d, 0, g_window, 0, st);
    o.DrawIndexedPrimitive(d, t, -(INT)m, m, nv, start + g_glowFrom * 3, g_glowTris);
    if (grey) o.SetTexture(d, 0, t0);
    if (t0) IDirect3DBaseTexture9_Release(t0);
    o.SetStreamSource(d, 0, vb, off, st); if (vb) IDirect3DVertexBuffer9_Release(vb);
    for (unsigned i = 0; i < COUNT(ts); i++) o.SetTextureStageState(d, 0, ts[i], ot[i]);
    for (unsigned i = 0; i < COUNT(k); i++) o.SetRenderState(d, k[i].type, old[i]);
}
static HRESULT drawStill(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT b, UINT m, UINT nv, UINT start, UINT n, Mesh *up, UINT stride) {
    if (g_shiny) return drawShiny(d, t, b, m, nv, start, n);
    if (g_bulb) return drawBulb(d, t, b, m, nv, start, n);
    if (up) {
        IDirect3DVertexBuffer9 *vb = NULL; UINT offset = 0; HRESULT hr;
        o.GetStreamSource(d, 0, &vb, &offset, &stride);
        o.SetStreamSource(d, 0, up->copy, 0, stride);
        hr = o.DrawIndexedPrimitive(d, t, -(INT)m, m, nv, start, n);
        o.SetStreamSource(d, 0, vb, offset, stride);
        if (vb) IDirect3DVertexBuffer9_Release(vb);
        return hr;
    }
    COMPAT_DRAW(o.DrawIndexedPrimitive(d, t, b, m, nv, start, n));
}
static HRESULT drawMesh(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT b, UINT m, UINT nv, UINT start, UINT n) {
    UINT stride = 0; g_shiny = g_bulb = g_moving = 0; g_window = NULL; g_plain = NULL; g_mesh = NULL; Mesh *up = upperLayer(d, t, b, m, nv, start, n, &stride);
    float c[3][4]; D3DMATRIX uv = {{{ 0 }}}, old; DWORD flags; HRESULT hr; IDirect3DVertexShader9 *vs = NULL;
    if (g_widen > 0.f && SUCCEEDED(o.GetVertexShader(d, &vs)) && vs && SUCCEEDED(o.GetVertexShaderConstantF(d, 0, c[0], 1))) { // c0: how far right on the picture
        IDirect3DVertexShader9_Release(vs); for (int i = 0; i < 4; i++) c[1][i] = c[0][i] * g_widen;
        o.SetVertexShaderConstantF(d, 0, c[1], 1); hr = drawStill(d, t, b, m, nv, start, n, up, stride); o.SetVertexShaderConstantF(d, 0, c[0], 1); return hr; }
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (!g_moving || FAILED(o.GetVertexShaderConstantF(d, VS_UV, c[0], 3))) return drawStill(d, t, b, m, nv, start, n, up, stride);
    uv._11 = c[0][0]; uv._21 = c[0][1]; uv._31 = uv._41 = c[0][2]; uv._12 = c[1][0]; uv._22 = c[1][1]; uv._32 = uv._42 = c[1][2]; uv._33 = uv._44 = 1.f;
    o.GetTransform(d, D3DTS_TEXTURE0, &old); o.GetTextureStageState(d, 0, D3DTSS_TEXTURETRANSFORMFLAGS, &flags);
    o.SetTransform(d, D3DTS_TEXTURE0, &uv); o.SetTextureStageState(d, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
    hr = drawStill(d, t, b, m, nv, start, n, up, stride);
    o.SetTransform(d, D3DTS_TEXTURE0, &old); o.SetTextureStageState(d, 0, D3DTSS_TEXTURETRANSFORMFLAGS, flags);
    return hr;
}
// Clouds: Direct3D takes the shift of a flat texture from row 3 of its matrix and ignores row 4, Remix reads row 4. Fill in both.
static HRESULT WINAPI hSetTransform(IDirect3DDevice9 *d, D3DTRANSFORMSTATETYPE k, const D3DMATRIX *in) {
    D3DMATRIX m;
    if (!in || k < D3DTS_TEXTURE0 || k > D3DTS_TEXTURE1 || in->_41 != 0.f || in->_42 != 0.f || (in->_31 == 0.f && in->_32 == 0.f)) return o.SetTransform(d, k, in);
    m = *in; m._41 = m._31; m._42 = m._32; return o.SetTransform(d, k, &m);
}
// Remix does not know every pair of blend factors and shows the rest as solid. Smoke uses such a pair; this one looks the same.
static DWORD fixBlend(IDirect3DDevice9 *d) { // returns the source factor to restore, or 0
    DWORD v = 0, s = 0;
    if (g_fvf != (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)) return 0;
    o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &v); if (!v) return 0;
    o.GetRenderState(d, D3DRS_DESTBLEND, &v); if (v != D3DBLEND_INVSRCALPHA) return 0;
    o.GetRenderState(d, D3DRS_SRCBLEND, &s); if (s != D3DBLEND_INVSRCCOLOR && s != D3DBLEND_SRCCOLOR) return 0;
    o.SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA); return s;
}
// The client makes objects see-through for half a second when they come into range or leave it (texture factor: black with the opacity as alpha).
// The fade into the sky skips see-through objects, so draw them solid where that fade is at work.
static int fadeBegin(IDirect3DDevice9 *d, DWORD *old) {
    DWORD v = 0; D3DMATRIX w; float org[2], cam[3], x, z; IDirect3DVertexShader9 *vs = NULL;
    if (!g_onScreen) return 0;
    o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &v); if (!v) return 0;
    o.GetRenderState(d, D3DRS_TEXTUREFACTOR, &v); if (v & 0xFFFFFF || v >= 0xFF000000u) return 0;
    o.GetRenderState(d, D3DRS_DESTBLEND, &v); if (v != D3DBLEND_INVSRCALPHA) return 0;
    o.GetVertexShader(d, &vs); if (!vs) return 0;
    IDirect3DVertexShader9_Release(vs);
    if (!mapOrigin(org, cam)) return 0;
    o.GetTransform(d, D3DTS_WORLD, &w); x = w._41 - cam[0]; z = w._43 - cam[2]; if (x * x + z * z < g_fadeMin * g_fadeMin) return 0;
    o.GetTextureStageState(d, 0, D3DTSS_ALPHAOP, &old[0]); o.GetTextureStageState(d, 0, D3DTSS_ALPHAARG1, &old[1]);
    o.SetRenderState(d, D3DRS_ALPHABLENDENABLE, FALSE); o.SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1); o.SetTextureStageState(d, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    return 1;
}
static HRESULT WINAPI hDIP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT b, UINT m, UINT nv, UINT start, UINT n) {
    unsigned lights = lightsOn(d); HRESULT hr; DWORD blend, old[2]; int solid; noteGlow(d, b + m, nv, n); blend = fixBlend(d); solid = fadeBegin(d, old);
    hr = drawMesh(d, t, b, m, nv, start, n);
    if (g_window) drawWindow(d, t, m, nv, start);
    if (blend) o.SetRenderState(d, D3DRS_SRCBLEND, blend);
    if (solid) { o.SetRenderState(d, D3DRS_ALPHABLENDENABLE, TRUE); o.SetTextureStageState(d, 0, D3DTSS_ALPHAOP, old[0]); o.SetTextureStageState(d, 0, D3DTSS_ALPHAARG1, old[1]); }
    if (lights) lightsOff(d, lights);
    return hr;
}
// Ground effects (selection and magic circles) are drawn at exactly the terrain height. A ray that passes through
// their transparent part would also skip the coplanar terrain and leave a hole, so raise them slightly.
#define GROUND_EFFECT_LIFT 0.15f
static int isGroundEffect(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, UINT stride) {
    DWORD v = 0; IDirect3DVertexShader9 *vs = NULL;
    if (t != D3DPT_TRIANGLEFAN || n != 2 || stride < 24 || stride > 64) return 0;
    if (g_fvf != (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)) return 0;
    o.GetRenderState(d, D3DRS_ZENABLE, &v); if (!v) return 0;
    o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &v); if (!v) return 0;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return 0; }
    return 1;
}
static const void *liftVerts(BYTE *out, const void *in, UINT stride) {
    memcpy(out, in, 4 * stride);
    for (int i = 0; i < 4; i++) ((float*)(out + i * stride))[1] += GROUND_EFFECT_LIFT;
    return out;
}
// Rivers, lakes and sea: the client puts a bump map in slot 0 for its pixel shader and the water colour in the texture factor.
// Remix shows the bump map as the colour, which is bright blue. Draw a ripple pattern made from it in the water colour instead.
static IDirect3DTexture9 *makeRipples(IDirect3DDevice9 *d, IDirect3DBaseTexture9 *bump) {
    IDirect3DTexture9 *t = (IDirect3DTexture9*)bump, *r = NULL; D3DSURFACE_DESC q; D3DLOCKED_RECT a, b; int bytes, bias, levels;
    if (IDirect3DBaseTexture9_GetType(bump) != D3DRTYPE_TEXTURE || FAILED(IDirect3DTexture9_GetLevelDesc(t, 0, &q))) return NULL;
    bytes = q.Format == D3DFMT_V8U8 ? 2 : q.Format == D3DFMT_Q8W8V8U8 || q.Format == D3DFMT_X8L8V8U8 || q.Format == D3DFMT_A8R8G8B8 || q.Format == D3DFMT_X8R8G8B8 ? 4 : 0;
    bias = q.Format == D3DFMT_A8R8G8B8 || q.Format == D3DFMT_X8R8G8B8; // these store 0..255 with red third, the others -128..127 with u first
    if (!bytes) return NULL;
    levels = IDirect3DTexture9_GetLevelCount(t);
    if (FAILED(o.CreateTexture(d, q.Width, q.Height, levels, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &r, NULL))) return NULL;
    for (int l = 0; l < levels; l++) {
        if (FAILED(IDirect3DTexture9_GetLevelDesc(t, l, &q)) || FAILED(IDirect3DTexture9_LockRect(t, l, &a, NULL, D3DLOCK_READONLY))) { IDirect3DTexture9_Release(r); return NULL; }
        if (SUCCEEDED(IDirect3DTexture9_LockRect(r, l, &b, NULL, 0))) {
            for (UINT y = 0; y < q.Height; y++) for (UINT x = 0; x < q.Width; x++) { const BYTE *c = (BYTE*)a.pBits + y * a.Pitch + x * bytes; int u = bias ? c[2] - 128 : (signed char)c[0], v = bias ? c[1] - 128 : (signed char)c[1], g = 170 + u - v; g = g < 90 ? 90 : g > 255 ? 255 : g;
                ((DWORD*)((BYTE*)b.pBits + y * b.Pitch))[x] = 0xFF000000u | g * 0x10101u; }
            IDirect3DTexture9_UnlockRect(r, l); }
        IDirect3DTexture9_UnlockRect(t, l); }
    return r;
}
static int drawWater(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, const void *v, UINT st, HRESULT *hr) {
    static const D3DTEXTURESTAGESTATETYPE ts[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1 }; static const DWORD tv[] = { D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_TFACTOR, D3DTOP_SELECTARG1, D3DTA_TFACTOR };
    static struct { IDirect3DBaseTexture9 *bump; IDirect3DTexture9 *ripples; } made[64]; static unsigned nmade; unsigned k;
    DWORD z = 0, ab = 0, old[5], op1; IDirect3DBaseTexture9 *t0 = NULL; IDirect3DPixelShader9 *ps = NULL; IDirect3DVertexShader9 *vs = NULL;
    if (t != D3DPT_TRIANGLEFAN || n != 2 || g_fvf != (D3DFVF_XYZ | D3DFVF_TEX3) || !g_onScreen) return 0;
    o.GetRenderState(d, D3DRS_ZENABLE, &z); o.GetRenderState(d, D3DRS_ALPHABLENDENABLE, &ab); if (!z || !ab) return 0;
    o.GetVertexShader(d, &vs); if (vs) { IDirect3DVertexShader9_Release(vs); return 0; }
    o.GetTexture(d, 0, &t0); if (!t0) return 0;
    for (k = 0; k < nmade; k++) if (made[k].bump == t0) break;
    if (k == nmade) { if (nmade == COUNT(made)) { IDirect3DBaseTexture9_Release(t0); return 0; } made[k].ripples = makeRipples(d, t0); IDirect3DBaseTexture9_AddRef(t0); made[nmade++].bump = t0; }
    o.GetPixelShader(d, &ps); if (ps) o.SetPixelShader(d, NULL);
    for (int i = 0; i < 5; i++) { o.GetTextureStageState(d, 0, ts[i], &old[i]); o.SetTextureStageState(d, 0, ts[i], tv[i]); }
    o.GetTextureStageState(d, 1, D3DTSS_COLOROP, &op1); o.SetTextureStageState(d, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    if (!made[k].ripples) o.SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    o.SetTexture(d, 0, (IDirect3DBaseTexture9*)made[k].ripples);
    *hr = o.DrawPrimitiveUP(d, t, n, v, st);
    o.SetTexture(d, 0, t0); IDirect3DBaseTexture9_Release(t0); o.SetTextureStageState(d, 1, D3DTSS_COLOROP, op1);
    for (int i = 0; i < 5; i++) o.SetTextureStageState(d, 0, ts[i], old[i]);
    if (ps) { o.SetPixelShader(d, ps); IDirect3DPixelShader9_Release(ps); }
    return 1;
}
static HRESULT WINAPI hDPUP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, const void *v, UINT st) {
    if (isGlowPaste(d, t, n, v, st) || (v && holdLabel(d, t, 0, n, v, st))) return D3D_OK;
    HRESULT hr; if (v && drawWater(d, t, n, v, st, &hr)) return hr;
    BYTE lifted[4 * 64]; if (isGroundEffect(d, t, n, st)) v = liftVerts(lifted, v, st); return o.DrawPrimitiveUP(d, t, n, v, st); }
static void hookDevice(IDirect3DDevice9 *d) {
    static int done; if (done) return; done = 1;
    IDirect3DDevice9Vtbl *t = d->lpVtbl; DWORD old;
    o = *t;
    if (!VirtualProtect(t, sizeof *t, PAGE_READWRITE, &old)) return;
    t->SetFVF = hSetFVF; t->SetVertexDeclaration = hSetVertexDeclaration; t->CreateVertexShader = hCreateVertexShader; t->EndScene = hEndScene; t->Reset = hReset; t->SetRenderTarget = hSetRenderTarget; t->SetLight = hSetLight;
    t->SetTransform = hSetTransform; t->DrawPrimitive = hDP; t->DrawIndexedPrimitive = hDIP; t->DrawPrimitiveUP = hDPUP;
    VirtualProtect(t, sizeof *t, old, &old);
}

static HRESULT (WINAPI *oCreateDevice)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
static HRESULT WINAPI hCreateDevice(IDirect3D9 *s, UINT a, D3DDEVTYPE t, HWND w, DWORD f, D3DPRESENT_PARAMETERS *p, IDirect3DDevice9 **out) {
    HRESULT hr = oCreateDevice(s, a, t, w, f, p, out);
    if (SUCCEEDED(hr) && out && *out) { hookDevice(*out); startDistance(p && p->hDeviceWindow ? p->hDeviceWindow : w); if (!g_setOption) startOptions(); }
    return hr;
}

__declspec(dllexport) IDirect3D9 *WINAPI Direct3DCreate9(UINT v) {
    if (!g_real) g_real = LoadLibraryA("d3d9_remix.dll");
    IDirect3D9 *(WINAPI *fn)(UINT) = g_real ? (void*)GetProcAddress(g_real, "Direct3DCreate9") : NULL;
    IDirect3D9 *d = fn ? fn(v) : NULL;
    if (d && d->lpVtbl->CreateDevice != hCreateDevice) {
        DWORD old; oCreateDevice = d->lpVtbl->CreateDevice;
        if (VirtualProtect(&d->lpVtbl->CreateDevice, 4, PAGE_READWRITE, &old)) { d->lpVtbl->CreateDevice = hCreateDevice; VirtualProtect(&d->lpVtbl->CreateDevice, 4, old, &old); }
    }
    return d;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID x) {
    (void)x;
    if (r == DLL_PROCESS_ATTACH) { g_self = h; DisableThreadLibraryCalls(h); }
    return TRUE;
}
