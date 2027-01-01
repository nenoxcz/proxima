// Stage 75: Direct3D 11 in a Windows program on Proxima, through DXVK's d3d11.dll and
// dxgi.dll on Vulkan. The shaders are written out as Shader Model 4 bytecode below (no
// HLSL compiler here). Headless: draw a triangle into a texture, read it back. With
// "win N": a window, a DXGI swap chain and N presented frames of a turning triangle.
// Prints "D3DTEST done, failures N of M"; the exit code is N.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

static int fails, checks;
static void check(int ok, const char* what) { checks++; if (!ok) { fails++; printf("D3DTEST FAIL %s\n", what); } }

// --- a DXBC container: ISGN, OSGN and SHDR -------------------------------------------------
typedef struct { const char* name; UINT index, sysval, reg; } sig_t;
static UINT put_sig(BYTE* o, const sig_t* s, int n) {
    UINT* d = (UINT*)o;
    d[0] = n; d[1] = 8;
    UINT str = 8 + 24 * n;
    BYTE* strs = o + str;
    UINT at = 0;
    for (int i = 0; i < n; i++) {
        UINT* e = d + 2 + i * 6;
        e[0] = str + at; e[1] = s[i].index; e[2] = s[i].sysval; e[3] = 3;   // float32
        e[4] = s[i].reg; e[5] = 0x0F | (0x0F << 8);                          // mask xyzw, all used
        strcpy((char*)strs + at, s[i].name);
        at += (UINT)strlen(s[i].name) + 1;
    }
    UINT len = str + at;
    while (len & 3) o[len++] = 0xAB;
    return len;
}
static SIZE_T make_dxbc(BYTE* out, const sig_t* in, int nin, const sig_t* outs, int nout, const UINT* tok, UINT ntok) {
    BYTE tmp[3][1024];
    UINT len[3];
    len[0] = put_sig(tmp[0], in, nin);
    len[1] = put_sig(tmp[1], outs, nout);
    memcpy(tmp[2], tok, ntok * 4);
    len[2] = ntok * 4;
    const char* tag[3] = { "ISGN", "OSGN", "SHDR" };
    UINT* h = (UINT*)out;
    memcpy(out, "DXBC", 4);
    memset(out + 4, 0, 16);
    h[5] = 1;
    h[7] = 3;
    UINT at = 32 + 3 * 4;
    for (int c = 0; c < 3; c++) {
        h[8 + c] = at;
        memcpy(out + at, tag[c], 4);
        *(UINT*)(out + at + 4) = len[c];
        memcpy(out + at + 8, tmp[c], len[c]);
        at += 8 + len[c];
    }
    h[6] = at;
    return at;
}
// vs_4_0: v0 POSITION, v1 COLOR -> o0 SV_Position, o1 COLOR
static const UINT vs_tok[] = {
    0x00010040, 26,
    0x0300005F, 0x001010F2, 0,              // dcl_input v0.xyzw
    0x0300005F, 0x001010F2, 1,              // dcl_input v1.xyzw
    0x04000067, 0x001020F2, 0, 1,           // dcl_output_siv o0.xyzw, position
    0x03000065, 0x001020F2, 1,              // dcl_output o1.xyzw
    0x05000036, 0x001020F2, 0, 0x00101E46, 0,   // mov o0, v0
    0x05000036, 0x001020F2, 1, 0x00101E46, 1,   // mov o1, v1
    0x0100003E,                             // ret
};
// ps_4_0: v1 COLOR (linear) -> o0 SV_Target
static const UINT ps_tok[] = {
    0x00000040, 14,
    0x03001062, 0x001010F2, 1,              // dcl_input_ps linear v1.xyzw
    0x03000065, 0x001020F2, 0,              // dcl_output o0.xyzw
    0x05000036, 0x001020F2, 0, 0x00101E46, 1,   // mov o0, v1
    0x0100003E,
};

typedef struct { float x, y, z, w, r, g, b, a; } vtx_t;

static LRESULT CALLBACK wproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static void triangle(vtx_t* v, float a) {
    for (int i = 0; i < 3; i++) {
        float t = a + i * 2.0943951f;
        v[i].x = 0.8f * sinf(t); v[i].y = 0.8f * cosf(t); v[i].z = 0.5f; v[i].w = 1;
        v[i].r = i == 0; v[i].g = i == 1; v[i].b = i == 2; v[i].a = 1;
    }
}

int main(int argc, char** argv) {
    int frames = (argc > 2 && !strcmp(argv[1], "win")) ? atoi(argv[2]) : 0;
    HWND w = NULL;
    if (frames) {
        WNDCLASSA wc = { 0 };
        wc.lpfnWndProc = wproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "d3dtest";
        RegisterClassA(&wc);
        w = CreateWindowExA(0, "d3dtest", "Direct3D 11 on Proxima", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                            80, 80, 496, 351, NULL, NULL, wc.hInstance, NULL);
        check(w != NULL, "a window");
    }
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    IDXGISwapChain* sc = NULL;
    D3D_FEATURE_LEVEL fl = 0;
    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr;
    if (frames) {
        DXGI_SWAP_CHAIN_DESC sd = { 0 };
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.OutputWindow = w;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 2, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    } else {
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 2, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    }
    printf("D3DTEST device: hr %08lx, feature level %x\n", (unsigned long)hr, (unsigned)fl);
    check(SUCCEEDED(hr) && dev, "D3D11 device");
    if (!dev) { printf("D3DTEST done, failures %d of %d\n", fails, checks); return fails; }

    IDXGIDevice* xd = NULL;
    IDXGIAdapter* ad = NULL;
    DXGI_ADAPTER_DESC adesc;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void**)&xd)) && SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad))
        && SUCCEEDED(IDXGIAdapter_GetDesc(ad, &adesc))) {
        char name[128];
        WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1, name, sizeof name, NULL, NULL);
        printf("D3DTEST adapter: %s, %u MB\n", name, (unsigned)(adesc.DedicatedVideoMemory >> 20));
    }

    static BYTE vsb[4096], psb[4096];
    sig_t vin[] = { { "POSITION", 0, 0, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t vout[] = { { "SV_Position", 0, 1, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t pin[] = { { "SV_Position", 0, 1, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t pout[] = { { "SV_Target", 0, 0, 0 } };
    SIZE_T vsn = make_dxbc(vsb, vin, 2, vout, 2, vs_tok, sizeof vs_tok / 4);
    SIZE_T psn = make_dxbc(psb, pin, 2, pout, 1, ps_tok, sizeof ps_tok / 4);
    ID3D11VertexShader* vs = NULL;
    ID3D11PixelShader* ps = NULL;
    check(SUCCEEDED(ID3D11Device_CreateVertexShader(dev, vsb, vsn, NULL, &vs)), "CreateVertexShader");
    check(SUCCEEDED(ID3D11Device_CreatePixelShader(dev, psb, psn, NULL, &ps)), "CreatePixelShader");
    D3D11_INPUT_ELEMENT_DESC ie[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3D11InputLayout* il = NULL;
    check(SUCCEEDED(ID3D11Device_CreateInputLayout(dev, ie, 2, vsb, vsn, &il)), "CreateInputLayout");
    D3D11_BUFFER_DESC bd = { sizeof(vtx_t) * 3, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    vtx_t tri[3];
    triangle(tri, 0);
    D3D11_SUBRESOURCE_DATA init = { tri, 0, 0 };
    ID3D11Buffer* vb = NULL;
    check(SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, &init, &vb)), "CreateBuffer");

    UINT W = 64, H = 64;
    ID3D11Texture2D* rt = NULL;
    if (sc) {
        IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void**)&rt);
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc(rt, &td);
        W = td.Width; H = td.Height;
        printf("D3DTEST back buffer %ux%u\n", W, H);
    } else {
        D3D11_TEXTURE2D_DESC td = { W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
        ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt);
    }
    ID3D11RenderTargetView* rtv = NULL;
    check(rt && SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)rt, NULL, &rtv)), "CreateRenderTargetView");

    UINT stride = sizeof(vtx_t), off = 0;
    D3D11_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 };
    float clear[4] = { 0.1f, 0.1f, 0.15f, 1 };
    #define DRAW() do { \
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL); \
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp); \
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear); \
        ID3D11DeviceContext_IASetInputLayout(ctx, il); \
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off); \
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); \
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0); \
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0); \
        ID3D11DeviceContext_Draw(ctx, 3, 0); } while (0)

    if (!sc) {
        DRAW();
        D3D11_TEXTURE2D_DESC sdsc = { W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 };
        ID3D11Texture2D* st = NULL;
        ID3D11Device_CreateTexture2D(dev, &sdsc, NULL, &st);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource*)st, (ID3D11Resource*)rt);
        D3D11_MAPPED_SUBRESOURCE m;
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m);
        check(SUCCEEDED(hr), "Map the copy");
        if (SUCCEEDED(hr)) {
            int lit = 0, bg = 0;
            for (UINT y = 0; y < H; y++)
                for (UINT x = 0; x < W; x++) {
                    UINT p = ((UINT*)((BYTE*)m.pData + y * m.RowPitch))[x];
                    if (p == 0xFF261A1A) bg++; else lit++;
                }
            UINT c = ((UINT*)((BYTE*)m.pData + (H / 2) * m.RowPitch))[W / 2];
            printf("D3DTEST triangle %ux%u: lit %d, background %d, center %08x\n", W, H, lit, bg, c);
            check(lit > 500 && lit < 1500 && bg > 2500, "the triangle covers part of the picture");
            check((c & 0xFF) > 40 && ((c >> 8) & 0xFF) > 40 && ((c >> 16) & 0xFF) > 40, "its middle mixes the three colours");
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)st, 0);
        }
    } else {
        DWORD t0 = GetTickCount();
        int shown = 0;
        MSG msg;
        for (int f = 0; f < frames; f++) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) f = frames; DispatchMessageA(&msg); }
            if (f >= frames) break;
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                triangle((vtx_t*)m.pData, f * 0.03f);
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)vb, 0);
            }
            DRAW();
            if (SUCCEEDED(IDXGISwapChain_Present(sc, 1, 0))) shown++;
        }
        printf("D3DTEST %d frames presented in %lu ms\n", shown, (unsigned long)(GetTickCount() - t0));
        check(shown > 0, "frames present");
    }
    printf("D3DTEST done, failures %d of %d\n", fails, checks);
    return fails;
}
