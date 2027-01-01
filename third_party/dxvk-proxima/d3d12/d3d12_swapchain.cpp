// Proxima's Direct3D 12: swap chain presenter. Written for Proxima; the flow
// (acquire, blit, submit, present, frame latency) follows DXVK's D3D11 presenter.
#include "d3d12_swapchain.h"
#include "../util/util_monitor.h"

namespace dxvk {

  static uint16_t MapGammaControlPoint(float x) {
    if (x < 0.0f) x = 0.0f;
    if (x > 1.0f) x = 1.0f;
    return uint16_t(65535.0f * x);
  }

  D3D12SwapChain::D3D12SwapChain(D3D12Device* device, D3D12CommandQueue* queue, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc)
  : m_device12(device), m_queue(queue), m_window(hWnd), m_desc(*pDesc),
    m_device(device->dxvk()), m_context(m_device->createContext()) {
    m_frameLatencySignal = new sync::CallbackFence(m_frameId);
    if (m_desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
      m_frameLatencyEvent = CreateSemaphore(nullptr, m_frameLatency, DXGI_MAX_SWAP_CHAIN_BUFFERS, nullptr);
    CreatePresenter();
    CreateBuffers();
    m_blitter = new DxvkSwapchainBlitter(m_device);
  }

  D3D12SwapChain::~D3D12SwapChain() {
    m_device->waitForSubmission(&m_presentStatus);
    m_device->waitForIdle();
    if (m_frameLatencyEvent)
      CloseHandle(m_frameLatencyEvent);
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIVkSwapChain)) {
      *ppvObject = ref(this);
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::GetDesc(DXGI_SWAP_CHAIN_DESC1* pDesc) {
    *pDesc = m_desc;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::GetAdapter(REFIID riid, void** ppvObject) {
    return m_device12->adapter()->QueryInterface(riid, ppvObject);
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::GetDevice(REFIID riid, void** ppDevice) {
    return m_queue->QueryInterface(riid, ppDevice);
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::GetImage(UINT BufferId, REFIID riid, void** ppBuffer) {
    if (!ppBuffer) return E_POINTER;
    *ppBuffer = nullptr;
    if (BufferId >= m_buffers.size())
      return DXGI_ERROR_INVALID_CALL;
    return m_buffers[BufferId]->QueryInterface(riid, ppBuffer);
  }

  UINT STDMETHODCALLTYPE D3D12SwapChain::GetImageIndex() { return m_index; }
  UINT STDMETHODCALLTYPE D3D12SwapChain::GetFrameLatency() { return m_frameLatency; }
  HANDLE STDMETHODCALLTYPE D3D12SwapChain::GetFrameLatencyEvent() { return m_frameLatencyEvent; }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::ChangeProperties(const DXGI_SWAP_CHAIN_DESC1* pDesc) {
    m_dirty |= m_desc.Format != pDesc->Format || m_desc.Width != pDesc->Width
            || m_desc.Height != pDesc->Height || m_desc.BufferCount != pDesc->BufferCount
            || m_desc.Flags != pDesc->Flags;
    m_desc = *pDesc;
    m_device->waitForIdle();
    CreateBuffers();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::SetPresentRegion(const RECT*) { return E_NOTIMPL; }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::SetGammaControl(UINT n, const DXGI_RGB* cps) {
    bool identity = true;
    if (n > 1) {
      std::array<DxvkGammaCp, 1025> cp;
      if (n > cp.size()) return E_INVALIDARG;
      for (uint32_t i = 0; i < n; i++) {
        uint16_t id = MapGammaControlPoint(float(i) / float(n - 1));
        cp[i].r = MapGammaControlPoint(cps[i].Red);
        cp[i].g = MapGammaControlPoint(cps[i].Green);
        cp[i].b = MapGammaControlPoint(cps[i].Blue);
        cp[i].a = 0;
        identity &= cp[i].r == id && cp[i].g == id && cp[i].b == id;
      }
      if (!identity) m_blitter->setGammaRamp(n, cp.data());
    }
    if (identity) m_blitter->setGammaRamp(0, nullptr);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::SetFrameLatency(UINT MaxLatency) {
    if (MaxLatency == 0 || MaxLatency > DXGI_MAX_SWAP_CHAIN_BUFFERS)
      return DXGI_ERROR_INVALID_CALL;
    if (m_frameLatencyEvent && MaxLatency > m_frameLatency)
      ReleaseSemaphore(m_frameLatencyEvent, MaxLatency - m_frameLatency, nullptr);
    m_frameLatency = MaxLatency;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12SwapChain::Present(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS*) {
    if (!(PresentFlags & DXGI_PRESENT_TEST)) {
      bool vsync = SyncInterval != 0;
      m_dirty |= vsync != m_vsync;
      m_vsync = vsync;
    }
    HRESULT hr = S_OK;
    if (!m_presenter->hasSwapChain()) {
      RecreateSwapChain(m_vsync);
      m_dirty = false;
    }
    if (!m_presenter->hasSwapChain())
      hr = DXGI_STATUS_OCCLUDED;
    if (m_device->getDeviceStatus() != VK_SUCCESS)
      hr = DXGI_ERROR_DEVICE_RESET;
    if ((PresentFlags & DXGI_PRESENT_TEST) || hr != S_OK)
      return hr;
    if (std::exchange(m_dirty, false))
      RecreateSwapChain(m_vsync);
    try {
      hr = PresentImage(SyncInterval);
    } catch (const DxvkError& e) {
      Logger::err(e.message());
      hr = E_FAIL;
    }
    return hr;
  }

  void STDMETHODCALLTYPE D3D12SwapChain::NotifyModeChange(BOOL Windowed, const DXGI_MODE_DESC* pDisplayMode) {
    if (Windowed || !pDisplayMode)
      m_displayRefreshRate = 0.0;
    else
      m_displayRefreshRate = double(pDisplayMode->RefreshRate.Numerator) / double(pDisplayMode->RefreshRate.Denominator);
    if (m_presenter != nullptr)
      m_presenter->setFrameRateLimiterRefreshRate(m_displayRefreshRate);
  }

  HRESULT D3D12SwapChain::PresentImage(UINT SyncInterval) {
    std::lock_guard<std::mutex> lock(m_queue->lock());
    // Everything the application queued so far goes to the device first.
    m_queue->flush();
    ++m_frameId;

    for (uint32_t i = 0; i < SyncInterval || i < 1; i++) {
      VkResult status = m_device->waitForSubmission(&m_presentStatus);
      if (status != VK_SUCCESS)
        RecreateSwapChain(m_vsync);
      if (!m_presenter->hasSwapChain())
        return DXGI_STATUS_OCCLUDED;

      vk::PresenterSync sync;
      uint32_t imageIndex = 0;
      status = m_presenter->acquireNextImage(sync, imageIndex);
      while (status != VK_SUCCESS && status != VK_SUBOPTIMAL_KHR) {
        RecreateSwapChain(m_vsync);
        if (!m_presenter->hasSwapChain())
          return DXGI_STATUS_OCCLUDED;
        status = m_presenter->acquireNextImage(sync, imageIndex);
      }

      m_context->beginRecording(m_device->createCommandList());
      m_blitter->presentImage(m_context.ptr(), m_imageViews.at(imageIndex), VkRect2D(),
        m_bufferViews.at(m_index), VkRect2D());
      if (i + 1 >= SyncInterval)
        m_context->signal(m_frameLatencySignal, m_frameId);

      m_presentStatus.result = VK_NOT_READY;
      m_device->submitCommandList(m_context->endRecording(), sync.acquire, sync.present);
      m_device->presentImage(m_presenter, &m_presentStatus);
    }

    // Flip model: the application draws into the next buffer.
    m_index = (m_index + 1) % uint32_t(m_buffers.size());

    uint32_t latency = std::min(m_frameLatency, m_desc.BufferCount + 1);
    m_frameLatencySignal->wait(m_frameId - latency);
    if (m_frameLatencyEvent) {
      m_frameLatencySignal->setCallback(m_frameId, [ev = m_frameLatencyEvent] () {
        ReleaseSemaphore(ev, 1, nullptr);
      });
    }
    return S_OK;
  }

  void D3D12SwapChain::RecreateSwapChain(BOOL Vsync) {
    m_device->waitForSubmission(&m_presentStatus);
    m_device->waitForIdle();
    m_presentStatus.result = VK_SUCCESS;
    vk::PresenterDesc d;
    d.imageExtent = { m_desc.Width, m_desc.Height };
    d.imageCount = m_desc.BufferCount + 1;
    d.numFormats = PickFormats(m_desc.Format, d.formats);
    d.numPresentModes = PickPresentModes(Vsync, d.presentModes);
    d.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    if (m_presenter->recreateSwapChain(d) != VK_SUCCESS)
      throw DxvkError("D3D12SwapChain: failed to recreate the swap chain");
    CreateRenderTargetViews();
  }

  void D3D12SwapChain::CreatePresenter() {
    DxvkDeviceQueue graphicsQueue = m_device->queues().graphics;
    vk::PresenterDevice pd;
    pd.queueFamily = graphicsQueue.queueFamily;
    pd.queue = graphicsQueue.queueHandle;
    pd.adapter = m_device->adapter()->handle();
    pd.features.fullScreenExclusive = m_device->extensions().extFullScreenExclusive;
    vk::PresenterDesc d;
    d.imageExtent = { m_desc.Width, m_desc.Height };
    d.imageCount = m_desc.BufferCount + 1;
    d.numFormats = PickFormats(m_desc.Format, d.formats);
    d.numPresentModes = PickPresentModes(false, d.presentModes);
    d.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    m_presenter = new vk::Presenter(m_window, m_device->adapter()->vki(), m_device->vkd(), pd, d);
    m_presenter->setFrameRateLimiterRefreshRate(m_displayRefreshRate);
    CreateRenderTargetViews();
  }

  void D3D12SwapChain::CreateRenderTargetViews() {
    vk::PresenterInfo info = m_presenter->info();
    m_imageViews.clear();
    m_imageViews.resize(info.imageCount);
    DxvkImageCreateInfo imageInfo;
    imageInfo.type = VK_IMAGE_TYPE_2D;
    imageInfo.format = info.format.format;
    imageInfo.flags = 0;
    imageInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.extent = { info.imageExtent.width, info.imageExtent.height, 1 };
    imageInfo.numLayers = 1;
    imageInfo.mipLevels = 1;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    imageInfo.stages = 0;
    imageInfo.access = 0;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    imageInfo.shared = VK_TRUE;
    DxvkImageViewCreateInfo viewInfo;
    viewInfo.type = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = info.format.format;
    viewInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    viewInfo.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.minLevel = 0; viewInfo.numLevels = 1;
    viewInfo.minLayer = 0; viewInfo.numLayers = 1;
    for (uint32_t i = 0; i < info.imageCount; i++) {
      Rc<DxvkImage> image = new DxvkImage(m_device.ptr(), imageInfo, m_presenter->getImage(i).image);
      m_imageViews[i] = new DxvkImageView(m_device->vkd(), image, viewInfo);
    }
  }

  void D3D12SwapChain::CreateBuffers() {
    m_buffers.clear();
    m_bufferViews.clear();
    m_index = 0;
    uint32_t count = std::max(m_desc.BufferCount, 1u);
    D3D12_RESOURCE_DESC rd = { };
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = std::max(m_desc.Width, 1u);
    rd.Height = std::max(m_desc.Height, 1u);
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = m_desc.Format;
    rd.SampleDesc = { 1, 0 };
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (m_desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS)
      rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES heap = { };
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    for (uint32_t i = 0; i < count; i++) {
      Com<D3D12Resource> r = new D3D12Resource(m_device12.ptr(), heap, D3D12_HEAP_FLAG_NONE, rd);
      DxvkImageViewCreateInfo v;
      v.type = VK_IMAGE_VIEW_TYPE_2D;
      v.format = r->image()->info().format;
      v.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
      v.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
      v.minLevel = 0; v.numLevels = 1;
      v.minLayer = 0; v.numLayers = 1;
      m_bufferViews.push_back(m_device->createImageView(r->image(), v));
      m_buffers.push_back(r);
    }
  }

  uint32_t D3D12SwapChain::PickFormats(DXGI_FORMAT Format, VkSurfaceFormatKHR* out) {
    uint32_t n = 0;
    switch (Format) {
      default:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
        out[n++] = { VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        out[n++] = { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        break;
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        out[n++] = { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        out[n++] = { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        break;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
        out[n++] = { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        out[n++] = { VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        break;
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        out[n++] = { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
        break;
    }
    return n;
  }

  uint32_t D3D12SwapChain::PickPresentModes(BOOL Vsync, VkPresentModeKHR* out) {
    uint32_t n = 0;
    if (Vsync) {
      out[n++] = VK_PRESENT_MODE_FIFO_KHR;
    } else {
      out[n++] = VK_PRESENT_MODE_IMMEDIATE_KHR;
      out[n++] = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    return n;
  }

}
