// Proxima's Direct3D 12: the presenter DXVK's DXGI swap chain drives.
// Written for Proxima; follows the shape of DXVK's D3D11 presenter (zlib licence).
#pragma once

#include "d3d12_objects.h"

#include "../dxgi/dxgi_swapchain.h"
#include "../dxvk/dxvk_swapchain_blitter.h"
#include "../vulkan/vulkan_presenter.h"
#include "../util/sync/sync_signal.h"

namespace dxvk {

  class D3D12SwapChain : public ComObject<IDXGIVkSwapChain> {
  public:
    D3D12SwapChain(D3D12Device* device, D3D12CommandQueue* queue, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc);
    ~D3D12SwapChain();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject);
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC1* pDesc);
    HRESULT STDMETHODCALLTYPE GetAdapter(REFIID riid, void** ppvObject);
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppDevice);
    HRESULT STDMETHODCALLTYPE GetImage(UINT BufferId, REFIID riid, void** ppBuffer);
    UINT STDMETHODCALLTYPE GetImageIndex();
    UINT STDMETHODCALLTYPE GetFrameLatency();
    HANDLE STDMETHODCALLTYPE GetFrameLatencyEvent();
    HRESULT STDMETHODCALLTYPE ChangeProperties(const DXGI_SWAP_CHAIN_DESC1* pDesc);
    HRESULT STDMETHODCALLTYPE SetPresentRegion(const RECT* pRegion);
    HRESULT STDMETHODCALLTYPE SetGammaControl(UINT NumControlPoints, const DXGI_RGB* pControlPoints);
    HRESULT STDMETHODCALLTYPE SetFrameLatency(UINT MaxLatency);
    HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters);
    void STDMETHODCALLTYPE NotifyModeChange(BOOL Windowed, const DXGI_MODE_DESC* pDisplayMode);

  private:
    Com<D3D12Device, false>       m_device12;
    Com<D3D12CommandQueue, false> m_queue;
    HWND                          m_window;
    DXGI_SWAP_CHAIN_DESC1         m_desc;
    Rc<DxvkDevice>                m_device;
    Rc<DxvkContext>               m_context;
    Rc<vk::Presenter>             m_presenter;
    Rc<DxvkSwapchainBlitter>      m_blitter;
    DxvkSubmitStatus              m_presentStatus;
    std::vector<Rc<DxvkImageView>> m_imageViews;       // Vulkan swap chain images
    std::vector<Com<D3D12Resource>> m_buffers;         // what the application draws into
    std::vector<Rc<DxvkImageView>> m_bufferViews;
    uint32_t                      m_index = 0;
    uint64_t                      m_frameId = DXGI_MAX_SWAP_CHAIN_BUFFERS;
    uint32_t                      m_frameLatency = 1;
    HANDLE                        m_frameLatencyEvent = nullptr;
    Rc<sync::CallbackFence>       m_frameLatencySignal;
    bool                          m_dirty = true;
    bool                          m_vsync = true;
    double                        m_displayRefreshRate = 0.0;

    void CreatePresenter();
    void CreateRenderTargetViews();
    void CreateBuffers();
    void RecreateSwapChain(BOOL Vsync);
    HRESULT PresentImage(UINT SyncInterval);
    uint32_t PickFormats(DXGI_FORMAT Format, VkSurfaceFormatKHR* pDstFormats);
    uint32_t PickPresentModes(BOOL Vsync, VkPresentModeKHR* pDstModes);
  };

}
