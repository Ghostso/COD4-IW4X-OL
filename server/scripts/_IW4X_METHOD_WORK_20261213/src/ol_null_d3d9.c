/* ol_null_d3d9.c -- minimal null IDirect3D9Ex / IDirect3DDevice9Ex so the CODOL
 * client renderer initialises headlessly (no display adapter in this session).
 *
 * The engine obtains D3D via LoadLibraryA("d3d9.dll") -> GetProcAddress(
 * "Direct3DCreate9Ex").  We intercept those three kernel32 calls for the exact
 * "d3d9.dll" handle and hand back a fake factory that creates a fake device.
 * All device/factory methods are naked thunks that return S_OK (eax=0) with the
 * correct stdcall stack cleanup; a handful of methods that must write out-params
 * are implemented specially.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

typedef struct { void *lpVtbl; } FakeObj;
static FakeObj g_fake9;     /* IDirect3D9Ex */
static FakeObj g_fakeDev;   /* IDirect3DDevice9Ex */
extern void ol_d3dlog(int vt, int idx);

static void fill_mode(D3DDISPLAYMODE *p)
{
    if (!p) return;
    p->Width = 1920; p->Height = 1080; p->RefreshRate = 60; p->Format = D3DFMT_X8R8G8B8;
}

/* Plausible D3D9 caps so the engine's shader-model/caps queries select a valid
 * path (zero caps made it index a profile table with 0 and deref 0x8). */
static void fill_caps(D3DCAPS9 *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->DeviceType = D3DDEVTYPE_HAL;
    p->MaxTextureWidth = 4096;
    p->MaxTextureHeight = 4096;
    p->MaxVolumeExtent = 1024;
    p->MaxTextureRepeat = 8192;
    p->MaxTextureAspectRatio = 8192;
    p->MaxAnisotropy = 16;
    p->MaxVertexW = 1e10f;
    p->MaxTextureBlendStages = 8;
    p->MaxSimultaneousTextures = 8;
    p->MaxStreams = 16;
    p->MaxStreamStride = 255;
    p->MaxPrimitiveCount = 0xAAAAAA;
    p->MaxVertexIndex = 0xFFFFFF;
    p->MaxVertexShaderConst = 256;
    p->MaxActiveLights = 8;
    p->MaxUserClipPlanes = 6;
    p->MaxVertexBlendMatrices = 4;
    p->MaxVertexBlendMatrixIndex = 0;
    p->VertexShaderVersion = 0xFFFE0300u;  /* D3DVS_VERSION(3,0) */
    p->PixelShaderVersion  = 0xFFFF0300u;  /* D3DPS_VERSION(3,0)  */
    p->PixelShader1xMaxValue = 8.0f;
    p->DevCaps = 0x00198400u;  /* +DRAWPRIMITIVES2EX|TLVERTEX*|RASTERCAPS */
    p->Caps = 0x00020000u;
    p->Caps2 = 0x20020003u;    /* DYNAMICTEXTURES | FULLSCREENGAMMA | +3 */
    p->Caps3 = 0x00000120u;    /* ALPHA_FULLSCREEN_FLIP_OR_DISCARD | COPY_TO_VIDMEM */
    p->PresentationIntervals = 0x80000005u;
    /* Capability table checks (see Com_Error cap table): DevCaps2.STREAMOFFSET
     * and StretchRectFilterCaps are fatal requirements. */
    p->DevCaps2 = 0x00000001u;            /* D3DDEVCAPS2_STREAMOFFSET */
    p->StretchRectFilterCaps = 0x00000201u;
    p->CursorCaps = 0x00000001u;
    p->PrimitiveMiscCaps = 0x002FCEF2u;
    p->RasterCaps = 0x0F736191u;
    p->ZCmpCaps = 0x000000FFu;
    p->SrcBlendCaps = 0x00003FFFu;
    p->DestBlendCaps = 0x00003FFFu;
    p->AlphaCmpCaps = 0x000000FFu;
    p->ShadeCaps = 0x00084208u;
    p->TextureCaps = 0x0001EC45u;
    p->TextureFilterCaps = 0x03030700u;
    p->CubeTextureFilterCaps = 0x03030300u;
    p->VolumeTextureFilterCaps = 0x03030300u;
    p->TextureAddressCaps = 0x0000003Fu;
    p->VolumeTextureAddressCaps = 0x0000003Fu;
    p->LineCaps = 0x0000001Fu;
    p->StencilCaps = 0x000001FFu;
    p->FVFCaps = 0x00100008u;
    p->TextureOpCaps = 0x03FFFFFEu;
    p->VertexProcessingCaps = 0x0000007Bu;
    p->DeclTypes = 0x000003FFu;
    p->NumSimultaneousRTs = 1;
}

/* --- factory (IDirect3D9Ex) specials --- */
static UINT WINAPI ol_f9_GetAdapterCount(void *self) { (void)self; ol_d3dlog(0,4); return 1; }
static UINT WINAPI ol_f9_GetAdapterModeCount(void *self, UINT a, D3DFORMAT f) { (void)self;(void)a;(void)f; ol_d3dlog(0,6); return 1; }
static UINT WINAPI ol_f9_GetAdapterModeCountEx(void *self, UINT a, const void *p) { (void)self;(void)a;(void)p; ol_d3dlog(0,18); return 1; }
static HRESULT WINAPI ol_f9_GetAdapterIdentifier(void *self, UINT a, DWORD flags, D3DADAPTER_IDENTIFIER9 *p)
{
    (void)self;(void)a;(void)flags; ol_d3dlog(0,5);
    if (p) {
        memset(p, 0, sizeof(*p));
        strcpy(p->Driver, "d3d9.dll");
        strcpy(p->Description, "Null D3D9 Adapter");
        strcpy(p->DeviceName, "\\\\.\\DISPLAY1");
        p->VendorId = 0x10DE; p->DeviceId = 0x0400;
        p->DeviceIdentifier.Data1 = 0x11111111u;
        p->WHQLLevel = 1;
    }
    return 0;
}
static HRESULT WINAPI ol_f9_GetAdapterDisplayMode(void *self, UINT a, D3DDISPLAYMODE *p)
{ (void)self;(void)a; ol_d3dlog(0,8); fill_mode(p); return 0; }
static HRESULT WINAPI ol_f9_EnumAdapterModes(void *self, UINT a, D3DFORMAT f, UINT m, D3DDISPLAYMODE *p)
{ (void)self;(void)a;(void)f;(void)m; fill_mode(p); return 0; }
static HRESULT WINAPI ol_f9_CreateDevice(void *self, UINT a, D3DDEVTYPE t, HWND w, DWORD b, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out)
{ (void)self;(void)a;(void)t;(void)w;(void)b;(void)pp; ol_d3dlog(0,16); if (out) *out = (IDirect3DDevice9 *)&g_fakeDev; return 0; }
static HRESULT WINAPI ol_f9_CreateDeviceEx(void *self, UINT a, D3DDEVTYPE t, HWND w, DWORD b, D3DPRESENT_PARAMETERS *pp, D3DDISPLAYMODEEX *fm, IDirect3DDevice9Ex **out)
{ (void)self;(void)a;(void)t;(void)w;(void)b;(void)pp;(void)fm; ol_d3dlog(0,21); if (out) *out = (IDirect3DDevice9Ex *)&g_fakeDev; return 0; }
static HRESULT WINAPI ol_f9_GetDeviceCaps(void *self, UINT a, D3DDEVTYPE t, D3DCAPS9 *p)
{ (void)self;(void)a;(void)t; ol_d3dlog(0,14); fill_caps(p); return 0; }
static HMONITOR WINAPI ol_f9_GetAdapterMonitor(void *self, UINT a)
{
    typedef HMONITOR (WINAPI *fn_mfp)(POINT, DWORD);
    static fn_mfp p_mfp = 0;
    static int tried = 0;
    POINT pt;
    (void)self; (void)a; ol_d3dlog(0,15);
    if (!tried) {
        HMODULE u32 = GetModuleHandleA("user32.dll");
        if (!u32) u32 = LoadLibraryA("user32.dll");
        if (u32) p_mfp = (fn_mfp)GetProcAddress(u32, "MonitorFromPoint");
        tried = 1;
    }
    pt.x = 0; pt.y = 0;
    if (p_mfp) return p_mfp(pt, MONITOR_DEFAULTTOPRIMARY);
    return (HMONITOR)(uintptr_t)1;
}

/* --- device (IDirect3DDevice9Ex) specials --- */
static HRESULT WINAPI ol_d_GetDeviceCaps(void *self, D3DCAPS9 *p)
{ (void)self; ol_d3dlog(1,7); fill_caps(p); return 0; }
static HRESULT WINAPI ol_d_GetCreationParameters(void *self, D3DDEVICE_CREATION_PARAMETERS *p)
{ (void)self; ol_d3dlog(1,9); if (p) memset(p, 0, sizeof(*p)); return 0; }
static HRESULT WINAPI ol_d_GetDisplayMode(void *self, UINT sc, D3DDISPLAYMODE *p)
{ (void)self;(void)sc; ol_d3dlog(1,8); fill_mode(p); return 0; }

/* --- fake object for the renderer's upload helper (0xBF5170) -------------
 * The helper calls [obj->vtbl+0x2C] (index 11) with 4 arguments.  The renderer
 * table it reads obj from was frozen with a stale heap pointer, so hand the
 * probe a benign object with matching vtable layout. */
static FakeObj g_fakeUpload;
static int __stdcall up_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(6,0); return 0; }
static int __stdcall up_addref(void *a) { (void)a; ol_d3dlog(6,1); return 1; }
static int __stdcall up_release(void *a) { (void)a; ol_d3dlog(6,2); return 1; }
#define UPTHUNK(n) static int __stdcall up##n(void *a,int b,int c,int d,int e){ \
    (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(6,n); return 0; }
UPTHUNK(3) UPTHUNK(4) UPTHUNK(5) UPTHUNK(6) UPTHUNK(7) UPTHUNK(8)
UPTHUNK(9) UPTHUNK(10) UPTHUNK(11)
static int __stdcall up12(void *a) { (void)a; ol_d3dlog(6,12); return 0; }
UPTHUNK(13) UPTHUNK(14)
UPTHUNK(15)
static void *g_ol_null_vtupload[16] = {
    (void *)up_qi, (void *)up_addref, (void *)up_release,
    (void *)up3, (void *)up4, (void *)up5, (void *)up6, (void *)up7,
    (void *)up8, (void *)up9, (void *)up10, (void *)up11, (void *)up12,
    (void *)up13, (void *)up14, (void *)up15
};
void *ol_null_upload_object(void)
{
    g_fakeUpload.lpVtbl = g_ol_null_vtupload;
    return &g_fakeUpload;
}

/* --- fake swap chain / back-buffer surface -------------------------------
 * The renderer asks the device for its swap chain and back buffer and then
 * calls methods on the returned objects (ReleaseDC on the surface was the first
 * one hit).  Hand back persistent fake COM objects instead of leaving the
 * caller's out-parameter unwritten (a stale snapshot pointer faulted at
 * 0xBEFC6B). */
static FakeObj g_fakeSc;    /* IDirect3DSwapChain9 */
static FakeObj g_fakeSurf;  /* IDirect3DSurface9   */

static int __stdcall sc_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(2,0); return 0; }
static int __stdcall sc_addref(void *a) { (void)a; ol_d3dlog(2,1); return 1; }
static int __stdcall sc_release(void *a) { (void)a; ol_d3dlog(2,2); return 1; }
static int __stdcall sc_present(void *a, void *b, void *c, void *d, void *e)
{ (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(2,3); return 0; }
static int __stdcall sc_frontbuf(void *a, int b) { (void)a;(void)b; ol_d3dlog(2,4); return 0; }
static int __stdcall sc_getbackbuf(void *a, int b, int c, int d, IDirect3DSurface9 **out)
{ (void)a;(void)b;(void)c;(void)d; ol_d3dlog(2,5); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static int __stdcall sc_raster(void *a, int b) { (void)a;(void)b; ol_d3dlog(2,6); return 0; }
static int __stdcall sc_displaymode(void *a, int b) { (void)a;(void)b; ol_d3dlog(2,7); return 0; }
static int __stdcall sc_getdevice(void *a, int b) { (void)a;(void)b; ol_d3dlog(2,8); return 0; }
static int __stdcall sc_presentparams(void *a, int b) { (void)a;(void)b; ol_d3dlog(2,9); return 0; }
static void *g_ol_null_vtsc[10] = {
    (void *)sc_qi, (void *)sc_addref, (void *)sc_release, (void *)sc_present,
    (void *)sc_frontbuf, (void *)sc_getbackbuf, (void *)sc_raster,
    (void *)sc_displaymode, (void *)sc_getdevice, (void *)sc_presentparams
};

static int __stdcall su_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(3,0); return 0; }
static int __stdcall su_addref(void *a) { (void)a; ol_d3dlog(3,1); return 1; }
static int __stdcall su_release(void *a) { (void)a; ol_d3dlog(3,2); return 1; }
static int __stdcall su_getdevice(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,3); return 0; }
static int __stdcall su_setpriv(void *a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(3,4); return 0; }
static int __stdcall su_getpriv(void *a, int b, int c, int d) { (void)a;(void)b;(void)c;(void)d; ol_d3dlog(3,5); return 0; }
static int __stdcall su_freepriv(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,6); return 0; }
static int __stdcall su_setprio(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,7); return 0; }
static int __stdcall su_getprio(void *a) { (void)a; ol_d3dlog(3,8); return 0; }
static int __stdcall su_preload(void *a) { (void)a; ol_d3dlog(3,9); return 0; }
static DWORD WINAPI su_gettype(void *a) { (void)a; ol_d3dlog(3,10); return D3DRTYPE_SURFACE; }
static int __stdcall su_getcontainer(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(3,11); return 0; }
static HRESULT WINAPI su_getdesc(void *a, D3DSURFACE_DESC *p)
{
    (void)a; ol_d3dlog(3,12);
    if (p) {
        memset(p, 0, sizeof(*p));
        p->Format = D3DFMT_X8R8G8B8; p->Type = D3DRTYPE_SURFACE;
        p->Pool = D3DPOOL_DEFAULT; p->Width = 1920; p->Height = 1080;
        p->MultiSampleType = D3DMULTISAMPLE_NONE; p->Usage = 0;
    }
    return 0;
}
/* --- fake vertex / index buffers (IDirect3DVertexBuffer9) ------------------
 * The renderer locks dynamic buffers and writes vertex/index data through the
 * returned pointer; the Lock out-parameter must be a real buffer. */
static void *g_lockbuf = 0;
static void *lockbuf_get(void)
{
    if (!g_lockbuf)
        g_lockbuf = VirtualAlloc(NULL, 8u << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return g_lockbuf;
}
static FakeObj g_fakeVB, g_fakeIB;
static int __stdcall vb_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(7,0); return 0; }
static int __stdcall vb_addref(void *a) { (void)a; ol_d3dlog(7,1); return 1; }
static int __stdcall vb_release(void *a) { (void)a; ol_d3dlog(7,2); return 1; }
static int __stdcall vb_getdevice(void *a, int b) { (void)a;(void)b; ol_d3dlog(7,3); return 0; }
static int __stdcall vb_setpriv(void *a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(7,4); return 0; }
static int __stdcall vb_getpriv(void *a, int b, int c, int d) { (void)a;(void)b;(void)c;(void)d; ol_d3dlog(7,5); return 0; }
static int __stdcall vb_freepriv(void *a, int b) { (void)a;(void)b; ol_d3dlog(7,6); return 0; }
static int __stdcall vb_setprio(void *a, int b) { (void)a;(void)b; ol_d3dlog(7,7); return 0; }
static int __stdcall vb_getprio(void *a) { (void)a; ol_d3dlog(7,8); return 0; }
static int __stdcall vb_preload(void *a) { (void)a; ol_d3dlog(7,9); return 0; }
static DWORD WINAPI vb_gettype(void *a) { (void)a; ol_d3dlog(7,10); return D3DRTYPE_VERTEXBUFFER; }
static HRESULT WINAPI vb_lock(void *a, UINT off, UINT size, void **ppb, DWORD flags)
{
    (void)a;(void)off;(void)size;(void)flags; ol_d3dlog(7,11);
    if (ppb) *ppb = lockbuf_get();
    return 0;
}
static int __stdcall vb_unlock(void *a) { (void)a; ol_d3dlog(7,12); return 0; }
static HRESULT WINAPI vb_getdesc(void *a, D3DVERTEXBUFFER_DESC *p)
{ (void)a; ol_d3dlog(7,13); if (p) { memset(p, 0, sizeof(*p)); p->Type = D3DRTYPE_VERTEXBUFFER; p->Usage = D3DUSAGE_DYNAMIC; p->Pool = D3DPOOL_DEFAULT; p->FVF = 0; } return 0; }
static void *g_ol_null_vtvb[14] = {
    (void *)vb_qi, (void *)vb_addref, (void *)vb_release, (void *)vb_getdevice,
    (void *)vb_setpriv, (void *)vb_getpriv, (void *)vb_freepriv, (void *)vb_setprio,
    (void *)vb_getprio, (void *)vb_preload, (void *)vb_gettype, (void *)vb_lock,
    (void *)vb_unlock, (void *)vb_getdesc
};
static HRESULT WINAPI ol_d_CreateVertexBuffer(void *self, UINT len, DWORD usage, DWORD fvf,
                                              D3DPOOL pool, IDirect3DVertexBuffer9 **out, HANDLE *shared)
{ (void)self;(void)len;(void)usage;(void)fvf;(void)pool;(void)shared; ol_d3dlog(1,26);
  if (out) *out = (IDirect3DVertexBuffer9 *)&g_fakeVB; return 0; }
static HRESULT WINAPI ol_d_CreateIndexBuffer(void *self, UINT len, DWORD usage, D3DFORMAT fmt,
                                             D3DPOOL pool, IDirect3DIndexBuffer9 **out, HANDLE *shared)
{ (void)self;(void)len;(void)usage;(void)fmt;(void)pool;(void)shared; ol_d3dlog(1,27);
  if (out) *out = (IDirect3DIndexBuffer9 *)&g_fakeIB; return 0; }

static HRESULT WINAPI su_lockrect(void *a, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags)
{
    (void)a;(void)r;(void)flags; ol_d3dlog(3,13);
    if (lr) { lr->Pitch = 1920 * 4; lr->pBits = lockbuf_get(); }
    return 0;
}
static int __stdcall su_unlockrect(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,14); return 0; }
static int __stdcall su_getdc(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,15); return 0; }
static int __stdcall su_releasedc(void *a, int b) { (void)a;(void)b; ol_d3dlog(3,16); return 0; }
#define PADSURF(n) static int __stdcall pad_s##n(void *a,int b,int c,int d,int e){ \
    (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(9,n); return 0; }
PADSURF(17) PADSURF(18) PADSURF(19) PADSURF(20) PADSURF(21) PADSURF(22)
PADSURF(23) PADSURF(24) PADSURF(25) PADSURF(26) PADSURF(27) PADSURF(28)
PADSURF(29) PADSURF(30) PADSURF(31)
static void *g_ol_null_vtsurf[32] = {
    (void *)su_qi, (void *)su_addref, (void *)su_release, (void *)su_getdevice,
    (void *)su_setpriv, (void *)su_getpriv, (void *)su_freepriv, (void *)su_setprio,
    (void *)su_getprio, (void *)su_preload, (void *)su_gettype,
    (void *)su_getcontainer, (void *)su_getdesc, (void *)su_lockrect,
    (void *)su_unlockrect, (void *)su_getdc, (void *)su_releasedc,
    (void *)pad_s17, (void *)pad_s18, (void *)pad_s19, (void *)pad_s20,
    (void *)pad_s21, (void *)pad_s22, (void *)pad_s23, (void *)pad_s24,
    (void *)pad_s25, (void *)pad_s26, (void *)pad_s27, (void *)pad_s28,
    (void *)pad_s29, (void *)pad_s30, (void *)pad_s31
};

static HRESULT WINAPI ol_d_GetSwapChain(void *self, UINT bb, IDirect3DSwapChain9 **out)
{ (void)self;(void)bb; ol_d3dlog(1,14); if (out) *out = (IDirect3DSwapChain9 *)&g_fakeSc; return 0; }
static UINT WINAPI ol_d_GetNumberOfSwapChains(void *self) { (void)self; ol_d3dlog(1,15); return 1; }
static HRESULT WINAPI ol_d_GetBackBuffer(void *self, UINT sc, UINT bb, D3DBACKBUFFER_TYPE t, IDirect3DSurface9 **out)
{ (void)self;(void)sc;(void)bb;(void)t; ol_d3dlog(1,18); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }

/* --- fake texture (IDirect3DTexture9, 22 methods) ------------------------
 * device->CreateTexture's out-parameter must be written: the renderer stores
 * the resulting texture in its render-target records and later calls
 * texture->GetLevelDesc (0xBE7A10) on it. */
static FakeObj g_fakeTex;   /* IDirect3DTexture9 */

static void fill_surf_desc(D3DSURFACE_DESC *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->Format = D3DFMT_X8R8G8B8; p->Type = D3DRTYPE_TEXTURE;
    p->Pool = D3DPOOL_DEFAULT; p->Width = 1920; p->Height = 1080;
    p->MultiSampleType = D3DMULTISAMPLE_NONE;
}
static int __stdcall tx_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(4,0); return 0; }
static int __stdcall tx_addref(void *a) { (void)a; ol_d3dlog(4,1); return 1; }
static int __stdcall tx_release(void *a) { (void)a; ol_d3dlog(4,2); return 1; }
static int __stdcall tx_getdevice(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,3); return 0; }
static int __stdcall tx_setpriv(void *a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; ol_d3dlog(4,4); return 0; }
static int __stdcall tx_getpriv(void *a, int b, int c, int d) { (void)a;(void)b;(void)c;(void)d; ol_d3dlog(4,5); return 0; }
static int __stdcall tx_freepriv(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,6); return 0; }
static int __stdcall tx_setprio(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,7); return 0; }
static int __stdcall tx_getprio(void *a) { (void)a; ol_d3dlog(4,8); return 0; }
static int __stdcall tx_preload(void *a) { (void)a; ol_d3dlog(4,9); return 0; }
static DWORD WINAPI tx_gettype(void *a) { (void)a; ol_d3dlog(4,10); return D3DRTYPE_TEXTURE; }
static int __stdcall tx_setlod(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,11); return 0; }
static DWORD WINAPI tx_getlod(void *a) { (void)a; ol_d3dlog(4,12); return 0; }
static DWORD WINAPI tx_getlevelcount(void *a) { (void)a; ol_d3dlog(4,13); return 1; }
static int __stdcall tx_setagf(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,14); return 0; }
static int __stdcall tx_getagf(void *a) { (void)a; ol_d3dlog(4,15); return 0; }
static int __stdcall tx_genmip(void *a) { (void)a; ol_d3dlog(4,16); return 0; }
static HRESULT WINAPI tx_getleveldesc(void *a, UINT lvl, D3DSURFACE_DESC *p)
{ (void)a;(void)lvl; ol_d3dlog(4,17); fill_surf_desc(p); return 0; }
static HRESULT WINAPI tx_getlevel(void *a, UINT lvl, IDirect3DSurface9 **out)
{ (void)a;(void)lvl; ol_d3dlog(4,18); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI tx_lockrect(void *a, UINT level, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags)
{
    (void)a;(void)level;(void)r;(void)flags; ol_d3dlog(4,19);
    if (lr) {
        lr->Pitch = 1920 * 4;
        lr->pBits = lockbuf_get();
    }
    return 0;
}
static int __stdcall tx_unlockrect(void *a, int b) { (void)a;(void)b; ol_d3dlog(4,20); return 0; }
static int __stdcall tx_adddirty(void *a, void *b) { (void)a;(void)b; ol_d3dlog(4,21); return 0; }
static void *g_ol_null_vttex[22] = {
    (void *)tx_qi, (void *)tx_addref, (void *)tx_release, (void *)tx_getdevice,
    (void *)tx_setpriv, (void *)tx_getpriv, (void *)tx_freepriv, (void *)tx_setprio,
    (void *)tx_getprio, (void *)tx_preload, (void *)tx_gettype, (void *)tx_setlod,
    (void *)tx_getlod, (void *)tx_getlevelcount, (void *)tx_setagf, (void *)tx_getagf,
    (void *)tx_genmip, (void *)tx_getleveldesc, (void *)tx_getlevel, (void *)tx_lockrect,
    (void *)tx_unlockrect, (void *)tx_adddirty
};

static FakeObj g_fakeVolTex;   /* IDirect3DVolumeTexture9 */
static FakeObj g_fakeCubeTex;  /* IDirect3DCubeTexture9 */
static HRESULT WINAPI vtx_getleveldesc(void *a, UINT lvl, D3DVOLUME_DESC *p)
{
    (void)a;(void)lvl; ol_d3dlog(9,17);
    if (p) {
        memset(p, 0, sizeof(*p));
        p->Format = D3DFMT_X8R8G8B8; p->Type = D3DRTYPE_VOLUMETEXTURE;
        p->Pool = D3DPOOL_DEFAULT; p->Width = 4; p->Height = 4; p->Depth = 4;
    }
    return 0;
}
static HRESULT WINAPI vtx_getvolumelevel(void *a, UINT lvl, IDirect3DVolume9 **out)
{ (void)a;(void)lvl; ol_d3dlog(9,18); if (out) *out = NULL; return 0x80004005; /* E_FAIL: never S_OK with a NULL interface */ }
static HRESULT WINAPI vtx_lockbox(void *a, UINT lvl, D3DLOCKED_BOX *lb, const D3DBOX *b, DWORD flags)
{
    (void)a;(void)lvl;(void)b;(void)flags; ol_d3dlog(9,19);
    if (lb) {
        lb->RowPitch = 1920 * 4;
        lb->SlicePitch = 0;
        lb->pBits = lockbuf_get();
    }
    return 0;
}
static DWORD WINAPI vtx_gettype(void *a) { (void)a; ol_d3dlog(9,10); return D3DRTYPE_VOLUMETEXTURE; }
static void *g_ol_null_vtvoltex[22] = {
    (void *)tx_qi, (void *)tx_addref, (void *)tx_release, (void *)tx_getdevice,
    (void *)tx_setpriv, (void *)tx_getpriv, (void *)tx_freepriv, (void *)tx_setprio,
    (void *)tx_getprio, (void *)tx_preload, (void *)vtx_gettype, (void *)tx_setlod,
    (void *)tx_getlod, (void *)tx_getlevelcount, (void *)tx_setagf, (void *)tx_getagf,
    (void *)tx_genmip, (void *)vtx_getleveldesc, (void *)vtx_getvolumelevel, (void *)vtx_lockbox,
    (void *)tx_unlockrect, (void *)tx_adddirty
};

static DWORD WINAPI ctx_gettype(void *a) { (void)a; ol_d3dlog(10,10); return D3DRTYPE_CUBETEXTURE; }
/* Cube GetLevelDesc takes (Face, Level, pDesc) -- 4 args incl. this.  The 2D
 * texture's tx_getleveldesc has only (Level, pDesc); reusing it here left the
 * stdcall stack 4 bytes short. */
static HRESULT WINAPI ctx_getleveldesc(void *a, int f, UINT lvl, D3DSURFACE_DESC *p)
{ (void)a;(void)f;(void)lvl; ol_d3dlog(10,17); fill_surf_desc(p); return 0; }
static HRESULT WINAPI ctx_getsurf(void *a, D3DCUBEMAP_FACES f, UINT lvl, IDirect3DSurface9 **out)
{ (void)a;(void)f;(void)lvl; ol_d3dlog(10,18); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI ctx_lockrect(void *a, D3DCUBEMAP_FACES f, UINT lvl, D3DLOCKED_RECT *lr, const RECT *r, DWORD flags)
{
    (void)a;(void)f;(void)lvl;(void)r;(void)flags; ol_d3dlog(10,19);
    if (lr) {
        lr->Pitch = 1920 * 4;
        lr->pBits = lockbuf_get();
    }
    return 0;
}
static int __stdcall ctx_unlockrect(void *a, int f, int lvl) { (void)a;(void)f;(void)lvl; ol_d3dlog(10,20); return 0; }
static int __stdcall ctx_adddirty(void *a, int f, int r) { (void)a;(void)f;(void)r; ol_d3dlog(10,21); return 0; }
static void *g_ol_null_vtcubetex[22] = {
    (void *)tx_qi, (void *)tx_addref, (void *)tx_release, (void *)tx_getdevice,
    (void *)tx_setpriv, (void *)tx_getpriv, (void *)tx_freepriv, (void *)tx_setprio,
    (void *)tx_getprio, (void *)tx_preload, (void *)ctx_gettype, (void *)tx_setlod,
    (void *)tx_getlod, (void *)tx_getlevelcount, (void *)tx_setagf, (void *)tx_getagf,
    (void *)tx_genmip, (void *)ctx_getleveldesc, (void *)ctx_getsurf, (void *)ctx_lockrect,
    (void *)ctx_unlockrect, (void *)ctx_adddirty
};

static HRESULT WINAPI ol_d_CreateTexture(void *self, UINT w, UINT h, UINT lv, DWORD usage,
                                         D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture9 **out,
                                         HANDLE *shared)
{ (void)self;(void)w;(void)h;(void)lv;(void)usage;(void)fmt;(void)pool;(void)shared; ol_d3dlog(1,23);
  if (out) *out = (IDirect3DTexture9 *)&g_fakeTex; return 0; }
static HRESULT WINAPI ol_d_CreateVolumeTexture(void *self, UINT w, UINT h, UINT d, UINT lv, DWORD usage,
                                               D3DFORMAT fmt, D3DPOOL pool, IDirect3DVolumeTexture9 **out,
                                               HANDLE *shared)
{ (void)self;(void)w;(void)h;(void)d;(void)lv;(void)usage;(void)fmt;(void)pool;(void)shared; ol_d3dlog(1,24);
  if (out) *out = (IDirect3DVolumeTexture9 *)&g_fakeVolTex; return 0; }
static HRESULT WINAPI ol_d_CreateCubeTexture(void *self, UINT edge, UINT lv, DWORD usage,
                                             D3DFORMAT fmt, D3DPOOL pool, IDirect3DCubeTexture9 **out,
                                             HANDLE *shared)
{ (void)self;(void)edge;(void)lv;(void)usage;(void)fmt;(void)pool;(void)shared; ol_d3dlog(1,25);
  if (out) *out = (IDirect3DCubeTexture9 *)&g_fakeCubeTex; return 0; }
static HRESULT WINAPI ol_d_CreateRenderTarget(void *self, UINT w, UINT h, D3DFORMAT fmt,
                                              D3DMULTISAMPLE_TYPE ms, DWORD mq, BOOL lock,
                                              IDirect3DSurface9 **out, HANDLE *shared)
{ (void)self;(void)w;(void)h;(void)fmt;(void)ms;(void)mq;(void)lock;(void)shared; ol_d3dlog(1,28);
  if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI ol_d_CreateDepthStencilSurface(void *self, UINT w, UINT h, D3DFORMAT fmt,
                                                     D3DMULTISAMPLE_TYPE ms, DWORD mq, BOOL disc,
                                                     IDirect3DSurface9 **out, HANDLE *shared)
{ (void)self;(void)w;(void)h;(void)fmt;(void)ms;(void)mq;(void)disc;(void)shared; ol_d3dlog(1,29);
  if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI ol_d_GetDirect3D(void *self, IDirect3D9 **out)
{ (void)self; ol_d3dlog(1,6); if (out) *out = (IDirect3D9 *)&g_fake9; return 0; }
static HRESULT WINAPI ol_d_GetRenderTarget(void *self, DWORD idx, IDirect3DSurface9 **out)
{ (void)self;(void)idx; ol_d3dlog(1,38); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI ol_d_GetDepthStencilSurface(void *self, IDirect3DSurface9 **out)
{ (void)self; ol_d3dlog(1,40); if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static HRESULT WINAPI ol_d_GetTexture(void *self, DWORD stage, IDirect3DBaseTexture9 **out)
{ (void)self;(void)stage; ol_d3dlog(1,64); if (out) *out = (IDirect3DBaseTexture9 *)&g_fakeTex; return 0; }
static HRESULT WINAPI ol_d_CreateOffscreenPlainSurface(void *self, UINT w, UINT h, D3DFORMAT fmt,
                                                       D3DPOOL pool, IDirect3DSurface9 **out, HANDLE *shared)
{ (void)self;(void)w;(void)h;(void)fmt;(void)pool;(void)shared; ol_d3dlog(1,36);
  if (out) *out = (IDirect3DSurface9 *)&g_fakeSurf; return 0; }
static FakeObj g_fakeQuery; /* IDirect3DQuery9 */
static int __stdcall q_qi(void *a, int b, int c) { (void)a;(void)b;(void)c; ol_d3dlog(8,0); return 0; }
static int __stdcall q_addref(void *a) { (void)a; ol_d3dlog(8,1); return 1; }
static int __stdcall q_release(void *a) { (void)a; ol_d3dlog(8,2); return 1; }
static int __stdcall q_getdevice(void *a, int b) { (void)a;(void)b; ol_d3dlog(8,3); return 0; }
static DWORD WINAPI q_gettype(void *a) { (void)a; ol_d3dlog(8,4); return D3DQUERYTYPE_EVENT; }
static DWORD WINAPI q_getdatasize(void *a) { (void)a; ol_d3dlog(8,5); return sizeof(BOOL); }
static HRESULT WINAPI q_issue(void *a, DWORD flags) { (void)a;(void)flags; ol_d3dlog(8,6); return 0; }
static HRESULT WINAPI q_getdata(void *a, void *data, DWORD size, DWORD flags)
{
    (void)a;(void)flags; ol_d3dlog(8,7);
    if (data && size >= 4) *(DWORD *)data = 1;
    return 0; /* S_OK */
}
static void *g_ol_null_vtquery[8] = {
    (void *)q_qi, (void *)q_addref, (void *)q_release, (void *)q_getdevice,
    (void *)q_gettype, (void *)q_getdatasize, (void *)q_issue, (void *)q_getdata
};

static HRESULT WINAPI ol_d_CreateAdditionalSwapChain(void *self, D3DPRESENT_PARAMETERS *pp,
                                                     IDirect3DSwapChain9 **out)
{ (void)self;(void)pp; ol_d3dlog(1,13); if (out) *out = (IDirect3DSwapChain9 *)&g_fakeSc; return 0; }
static HRESULT WINAPI ol_d_CreateQuery(void *self, D3DQUERYTYPE type, IDirect3DQuery9 **out)
{
    (void)self; (void)type; ol_d3dlog(1,118);
    if (out) *out = (IDirect3DQuery9 *)&g_fakeQuery;
    return 0;
}

#include "ol_null_d3d9_vt.h"

/* --- interception --- */
#define FAKE_D3D9 ((HMODULE)(uintptr_t)0x1D3D9000u)
#define SLOT_LIB   0x00CA8158u   /* LoadLibraryA */
#define SLOT_GPA   0x00CA8150u   /* GetProcAddress */
#define SLOT_FREE  0x00CA8140u   /* FreeLibrary */

static HMODULE (WINAPI *g_realLib)(LPCSTR);
static FARPROC (WINAPI *g_realGpa)(HMODULE, LPCSTR);
static BOOL (WINAPI *g_realFree)(HMODULE);

static int ends_with_i(const char *s, const char *suf)
{
    size_t n, m; size_t i;
    if (!s || !suf) return 0;
    n = strlen(s); m = strlen(suf);
    if (m > n) return 0;
    for (i = 0; i < m; ++i) {
        char a = s[n - m + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static IDirect3D9Ex *WINAPI ol_Direct3DCreate9Ex(UINT sdk, IDirect3D9Ex **out)
{ (void)sdk; if (out) *out = (IDirect3D9Ex *)&g_fake9; return (IDirect3D9Ex *)&g_fake9; }
static IDirect3D9 *WINAPI ol_Direct3DCreate9(UINT sdk)
{ (void)sdk; return (IDirect3D9 *)&g_fake9; }

static HMODULE WINAPI h_Lib(LPCSTR name)
{
    if (name && ends_with_i(name, "d3d9.dll")) return FAKE_D3D9;
    return g_realLib ? g_realLib(name) : NULL;
}
static FARPROC WINAPI h_Gpa(HMODULE h, LPCSTR name)
{
    if (h == FAKE_D3D9 && name) {
        if (strcmp(name, "Direct3DCreate9Ex") == 0) return (FARPROC)&ol_Direct3DCreate9Ex;
        if (strcmp(name, "Direct3DCreate9") == 0)   return (FARPROC)&ol_Direct3DCreate9;
        return NULL;
    }
    return g_realGpa ? g_realGpa(h, name) : NULL;
}
static BOOL WINAPI h_Free(HMODULE h)
{
    if (h == FAKE_D3D9) return TRUE;
    return g_realFree ? g_realFree(h) : TRUE;
}

void ol_null_d3d9_install(void)
{
    DWORD old = 0;
    g_fake9.lpVtbl = g_ol_null_vt9;
    g_fakeDev.lpVtbl = g_ol_null_vtdev;
    g_fakeSc.lpVtbl = g_ol_null_vtsc;
    g_fakeSurf.lpVtbl = g_ol_null_vtsurf;
    g_fakeTex.lpVtbl = g_ol_null_vttex;
    g_fakeVolTex.lpVtbl = g_ol_null_vtvoltex;
    g_fakeCubeTex.lpVtbl = g_ol_null_vtcubetex;
    g_fakeVB.lpVtbl = g_ol_null_vtvb;
    g_fakeIB.lpVtbl = g_ol_null_vtvb;
    g_fakeQuery.lpVtbl = g_ol_null_vtquery;
    g_realLib  = (HMODULE (WINAPI *)(LPCSTR))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_LIB;
    g_realGpa  = (FARPROC (WINAPI *)(HMODULE, LPCSTR))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_GPA;
    g_realFree = (BOOL (WINAPI *)(HMODULE))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_FREE;
    if (VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) {
        *(volatile uint32_t *)(uintptr_t)SLOT_LIB  = (uint32_t)(uintptr_t)&h_Lib;
        *(volatile uint32_t *)(uintptr_t)SLOT_GPA  = (uint32_t)(uintptr_t)&h_Gpa;
        *(volatile uint32_t *)(uintptr_t)SLOT_FREE = (uint32_t)(uintptr_t)&h_Free;
        VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    }
    printf("[null-d3d9] installed (vt9=%d vtdev=%d) fake9=%p fakeDev=%p fakeSc=%p fakeSurf=%p fakeTex=%p\n",
           OL_NULL_VT9_COUNT, OL_NULL_VTDEV_COUNT,
           (void *)&g_fake9, (void *)&g_fakeDev, (void *)&g_fakeSc,
           (void *)&g_fakeSurf, (void *)&g_fakeTex);
}
