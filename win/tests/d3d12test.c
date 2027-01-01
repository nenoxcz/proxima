// Stage 77: Direct3D 12 in a Windows program on Proxima, through Proxima's own d3d12.dll
// (on DXVK's Vulkan back end) and DXVK's dxgi.dll. Shader Model 4 bytecode is written out
// below as in d3dtest.c. Headless: draw into a texture, copy it to a readback buffer and
// look at the pixels (vertex colours, then a colour from root constants). With "win N":
// a window, a flip swap chain and N presented frames of a turning triangle.
// Prints "D3D12TEST done, failures N of M"; the exit code is N.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

static int fails, checks;
static void check(int ok, const char* what) { checks++; if (!ok) { fails++; printf("D3D12TEST FAIL %s\n", what); } }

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

// ps_4_0: o0 = cb0[0] (the colour comes from root constants)
static const UINT ps_cb_tok[] = {
    0x00000040, 16,
    0x04000059, 0x00208E46, 0, 1,           // dcl_constantbuffer cb0[1], immediateIndexed
    0x03000065, 0x001020F2, 0,              // dcl_output o0.xyzw
    0x06000036, 0x001020F2, 0, 0x00208E46, 0, 0,   // mov o0, cb0[0]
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

static ID3D12Device* dev;
static ID3D12CommandQueue* queue;
static ID3D12CommandAllocator* alloc;
static ID3D12GraphicsCommandList* list;
static ID3D12Fence* fence;
static UINT64 fenceValue;
static HANDLE fenceEvent;

static void run_and_wait(void) {
    ID3D12CommandList* l = (ID3D12CommandList*)list;
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &l);
    ID3D12CommandQueue_Signal(queue, fence, ++fenceValue);
    if (ID3D12Fence_GetCompletedValue(fence) < fenceValue) {
        ID3D12Fence_SetEventOnCompletion(fence, fenceValue, fenceEvent);
        WaitForSingleObject(fenceEvent, 20000);
    }
}

static ID3D12Resource* make_buffer(D3D12_HEAP_TYPE type, UINT64 size) {
    D3D12_HEAP_PROPERTIES hp = { type };
    D3D12_RESOURCE_DESC rd = { D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, { 1, 0 }, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE };
    ID3D12Resource* r = NULL;
    ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
        type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST,
        NULL, &IID_ID3D12Resource, (void**)&r);
    return r;
}

int main(int argc, char** argv) {
    int frames = (argc > 2 && !strcmp(argv[1], "win")) ? atoi(argv[2]) : 0;
    HRESULT hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void**)&dev);
    printf("D3D12TEST device: hr %08lx\n", (unsigned long)hr);
    check(SUCCEEDED(hr) && dev, "D3D12 device");
    if (!dev) { printf("D3D12TEST done, failures %d of %d\n", fails, checks); return fails; }

    D3D12_FEATURE_DATA_FEATURE_LEVELS fls;
    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_12_0 };
    fls.NumFeatureLevels = 3; fls.pFeatureLevelsRequested = want;
    check(SUCCEEDED(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fls, sizeof fls)), "CheckFeatureSupport");
    printf("D3D12TEST feature level %x\n", (unsigned)fls.MaxSupportedFeatureLevel);

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    check(SUCCEEDED(ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void**)&queue)), "CreateCommandQueue");
    check(SUCCEEDED(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void**)&alloc)), "CreateCommandAllocator");
    check(SUCCEEDED(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, &IID_ID3D12GraphicsCommandList, (void**)&list)), "CreateCommandList");
    ID3D12GraphicsCommandList_Close(list);
    check(SUCCEEDED(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void**)&fence)), "CreateFence");
    fenceEvent = CreateEventA(NULL, FALSE, FALSE, NULL);

    // Root signature: four root constants at b0, visible to the pixel shader.
    D3D12_ROOT_PARAMETER rp;
    memset(&rp, 0, sizeof rp);
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp.Constants.ShaderRegister = 0;
    rp.Constants.Num32BitValues = 4;
    rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rsd = { 1, &rp, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ID3DBlob* blob = NULL;
    ID3DBlob* err = NULL;
    ID3D12RootSignature* root = NULL;
    check(SUCCEEDED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)), "D3D12SerializeRootSignature");
    if (blob)
        check(SUCCEEDED(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
            &IID_ID3D12RootSignature, (void**)&root)), "CreateRootSignature");

    static BYTE vsb[4096], psb[4096], pscb[4096];
    sig_t vin[] = { { "POSITION", 0, 0, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t vout[] = { { "SV_Position", 0, 1, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t pin[] = { { "SV_Position", 0, 1, 0 }, { "COLOR", 0, 0, 1 } };
    sig_t pout[] = { { "SV_Target", 0, 0, 0 } };
    SIZE_T vsn = make_dxbc(vsb, vin, 2, vout, 2, vs_tok, sizeof vs_tok / 4);
    SIZE_T psn = make_dxbc(psb, pin, 2, pout, 1, ps_tok, sizeof ps_tok / 4);
    SIZE_T pscbn = make_dxbc(pscb, pin, 2, pout, 1, ps_cb_tok, sizeof ps_cb_tok / 4);
    D3D12_INPUT_ELEMENT_DESC ie[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
    memset(&pd, 0, sizeof pd);
    pd.pRootSignature = root;
    pd.VS.pShaderBytecode = vsb; pd.VS.BytecodeLength = vsn;
    pd.PS.pShaderBytecode = psb; pd.PS.BytecodeLength = psn;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = 0xFFFFFFFF;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.InputLayout.pInputElementDescs = ie; pd.InputLayout.NumElements = 2;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;
    ID3D12PipelineState *pso = NULL, *psoCb = NULL;
    check(SUCCEEDED(ID3D12Device_CreateGraphicsPipelineState(dev, &pd, &IID_ID3D12PipelineState, (void**)&pso)), "CreateGraphicsPipelineState");
    pd.PS.pShaderBytecode = pscb; pd.PS.BytecodeLength = pscbn;
    check(SUCCEEDED(ID3D12Device_CreateGraphicsPipelineState(dev, &pd, &IID_ID3D12PipelineState, (void**)&psoCb)), "a second pipeline (root constants)");

    ID3D12Resource* vb = make_buffer(D3D12_HEAP_TYPE_UPLOAD, sizeof(vtx_t) * 3);
    check(vb != NULL, "upload buffer");
    vtx_t* vmap = NULL;
    check(vb && SUCCEEDED(ID3D12Resource_Map(vb, 0, NULL, (void**)&vmap)) && vmap, "Map the upload buffer");
    if (vmap) triangle(vmap, 0);
    D3D12_VERTEX_BUFFER_VIEW vbv = { vb ? ID3D12Resource_GetGPUVirtualAddress(vb) : 0, sizeof(vtx_t) * 3, sizeof(vtx_t) };

    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    ID3D12DescriptorHeap* rtvHeap = NULL;
    check(SUCCEEDED(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void**)&rtvHeap)), "CreateDescriptorHeap");
    UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE rtvBase;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtvHeap, &rtvBase);

    UINT W = 64, H = 64;
    float clear[4] = { 0.1f, 0.1f, 0.15f, 1 };
    float cbColour[4] = { 0.25f, 0.5f, 0.75f, 1 };

    if (!frames) {
        D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC td = { D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET };
        D3D12_CLEAR_VALUE cv = { DXGI_FORMAT_R8G8B8A8_UNORM, { 0.1f, 0.1f, 0.15f, 1 } };
        ID3D12Resource* rt = NULL;
        check(SUCCEEDED(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv,
            &IID_ID3D12Resource, (void**)&rt)), "render target texture");
        ID3D12Device_CreateRenderTargetView(dev, rt, NULL, rtvBase);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
        UINT rows = 0; UINT64 rowSize = 0, total = 0;
        ID3D12Device_GetCopyableFootprints(dev, &td, 0, 1, 0, &fp, &rows, &rowSize, &total);
        printf("D3D12TEST footprint: pitch %u, rows %u, row %llu, total %llu\n", fp.Footprint.RowPitch, rows,
            (unsigned long long)rowSize, (unsigned long long)total);
        check(fp.Footprint.RowPitch == 256 && rows == 64 && rowSize == 256, "GetCopyableFootprints");
        ID3D12Resource* rb = make_buffer(D3D12_HEAP_TYPE_READBACK, total);

        for (int pass = 0; pass < 2; pass++) {
            ID3D12CommandAllocator_Reset(alloc);
            ID3D12GraphicsCommandList_Reset(list, alloc, pass ? psoCb : pso);
            D3D12_RESOURCE_BARRIER b;
            memset(&b, 0, sizeof b);
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = rt;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = pass ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_RENDER_TARGET;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            if (pass) ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
            if (pass) ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(list, 0, 4, cbColour, 0);
            D3D12_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 };
            D3D12_RECT sr = { 0, 0, (LONG)W, (LONG)H };
            ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
            ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sr);
            ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtvBase, FALSE, NULL);
            ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtvBase, clear, 0, NULL);
            ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &vbv);
            ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
            D3D12_TEXTURE_COPY_LOCATION dst = { rb, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            dst.PlacedFootprint = fp;
            D3D12_TEXTURE_COPY_LOCATION src = { rt, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            src.SubresourceIndex = 0;
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, NULL);
            check(SUCCEEDED(ID3D12GraphicsCommandList_Close(list)), "Close");
            run_and_wait();
            check(ID3D12Fence_GetCompletedValue(fence) >= fenceValue, "the fence reaches its value");

            BYTE* m = NULL;
            D3D12_RANGE rr = { 0, (SIZE_T)total };
            hr = rb ? ID3D12Resource_Map(rb, 0, &rr, (void**)&m) : E_FAIL;
            check(SUCCEEDED(hr) && m, "Map the readback buffer");
            if (m) {
                int lit = 0, bg = 0;
                for (UINT y = 0; y < H; y++)
                    for (UINT x = 0; x < W; x++) {
                        UINT p = ((UINT*)(m + y * fp.Footprint.RowPitch))[x];
                        if (p == 0xFF261A1A) bg++; else lit++;
                    }
                UINT c = ((UINT*)(m + (H / 2) * fp.Footprint.RowPitch))[W / 2];
                printf("D3D12TEST pass %d: lit %d, background %d, center %08x\n", pass, lit, bg, c);
                check(lit > 500 && lit < 1500 && bg > 2500, pass ? "the second triangle covers part of the picture" : "the triangle covers part of the picture");
                if (!pass)
                    check((c & 0xFF) > 40 && ((c >> 8) & 0xFF) > 40 && ((c >> 16) & 0xFF) > 40, "its middle mixes the three colours");
                else
                    check(abs((int)(c & 0xFF) - 64) <= 2 && abs((int)((c >> 8) & 0xFF) - 128) <= 2 && abs((int)((c >> 16) & 0xFF) - 191) <= 2,
                          "root constants colour the second triangle");
                ID3D12Resource_Unmap(rb, 0, NULL);
            }
        }
    } else {
        WNDCLASSA wc = { 0 };
        wc.lpfnWndProc = wproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "d3d12test";
        RegisterClassA(&wc);
        HWND w = CreateWindowExA(0, "d3d12test", "Direct3D 12 on Proxima", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 80, 80, 496, 351, NULL, NULL, wc.hInstance, NULL);
        check(w != NULL, "a window");
        IDXGIFactory2* f2 = NULL;
        check(SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory2, (void**)&f2)), "CreateDXGIFactory1");
        DXGI_SWAP_CHAIN_DESC1 sd;
        memset(&sd, 0, sizeof sd);
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1* sc1 = NULL;
        IDXGISwapChain3* sc = NULL;
        hr = f2 ? IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown*)queue, w, &sd, NULL, NULL, &sc1) : E_FAIL;
        check(SUCCEEDED(hr) && sc1, "CreateSwapChainForHwnd on the queue");
        if (sc1) IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain3, (void**)&sc);
        check(sc != NULL, "IDXGISwapChain3");
        ID3D12Resource* bufs[2] = { NULL, NULL };
        D3D12_CPU_DESCRIPTOR_HANDLE rtv[2];
        for (UINT i = 0; sc && i < 2; i++) {
            check(SUCCEEDED(IDXGISwapChain3_GetBuffer(sc, i, &IID_ID3D12Resource, (void**)&bufs[i])), "GetBuffer");
            rtv[i].ptr = rtvBase.ptr + i * inc;
            ID3D12Device_CreateRenderTargetView(dev, bufs[i], NULL, rtv[i]);
        }
        if (bufs[0]) {
            D3D12_RESOURCE_DESC bd;
            ID3D12Resource_GetDesc(bufs[0], &bd);
            W = (UINT)bd.Width; H = bd.Height;
            printf("D3D12TEST back buffers %ux%u\n", W, H);
        }
        DWORD t0 = GetTickCount();
        int shown = 0;
        MSG msg;
        for (int fr = 0; sc && fr < frames; fr++) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) fr = frames; DispatchMessageA(&msg); }
            if (fr >= frames) break;
            if (vmap) triangle(vmap, fr * 0.03f);
            UINT bi = IDXGISwapChain3_GetCurrentBackBufferIndex(sc);
            ID3D12CommandAllocator_Reset(alloc);
            ID3D12GraphicsCommandList_Reset(list, alloc, pso);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
            D3D12_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 };
            D3D12_RECT sr = { 0, 0, (LONG)W, (LONG)H };
            ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
            ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sr);
            ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv[bi], FALSE, NULL);
            ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv[bi], clear, 0, NULL);
            ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &vbv);
            ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
            ID3D12GraphicsCommandList_Close(list);
            ID3D12CommandList* l = (ID3D12CommandList*)list;
            ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &l);
            if (SUCCEEDED(IDXGISwapChain3_Present(sc, 1, 0))) shown++;
            // Wait for this frame before the vertex data is written again.
            ID3D12CommandQueue_Signal(queue, fence, ++fenceValue);
            if (ID3D12Fence_GetCompletedValue(fence) < fenceValue) {
                ID3D12Fence_SetEventOnCompletion(fence, fenceValue, fenceEvent);
                WaitForSingleObject(fenceEvent, 20000);
            }
        }
        printf("D3D12TEST %d frames presented in %lu ms\n", shown, (unsigned long)(GetTickCount() - t0));
        check(shown > 0, "frames present");
    }
    printf("D3D12TEST done, failures %d of %d\n", fails, checks);
    return fails;
}
