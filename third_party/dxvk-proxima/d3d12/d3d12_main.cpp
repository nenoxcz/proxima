// Proxima's Direct3D 12: the exported entry points of d3d12.dll. Written for Proxima.
#include "d3d12_objects.h"

namespace dxvk {
  Logger Logger::s_instance("d3d12.log");

  static DxvkDeviceFeatures D3D12DeviceFeatures(const Rc<DxvkAdapter>& adapter) {
    // The feature set DXVK's D3D11 asks for at feature level 11.0, with the parts
    // Proxima's CPU Vulkan lacks left optional.
    DxvkDeviceFeatures s = adapter->features();
    DxvkDeviceFeatures e = { };
    e.core.features.geometryShader = s.core.features.geometryShader;
    e.core.features.robustBufferAccess = VK_TRUE;
    e.core.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    e.core.features.depthBounds = s.core.features.depthBounds;
    e.shaderDrawParameters.shaderDrawParameters = VK_TRUE;
    e.khrTimelineSemaphore.timelineSemaphore = s.khrTimelineSemaphore.timelineSemaphore;
    e.extMemoryPriority.memoryPriority = s.extMemoryPriority.memoryPriority;
    e.extRobustness2.robustBufferAccess2 = s.extRobustness2.robustBufferAccess2;
    e.extRobustness2.robustImageAccess2 = s.extRobustness2.robustImageAccess2;
    e.extRobustness2.nullDescriptor = s.extRobustness2.nullDescriptor;
    e.extShaderDemoteToHelperInvocation.shaderDemoteToHelperInvocation = s.extShaderDemoteToHelperInvocation.shaderDemoteToHelperInvocation;
    e.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor = s.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor;
    e.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor = s.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor;
    if (s.extCustomBorderColor.customBorderColorWithoutFormat) {
      e.extCustomBorderColor.customBorderColors = VK_TRUE;
      e.extCustomBorderColor.customBorderColorWithoutFormat = VK_TRUE;
    }
    e.core.features.depthClamp = VK_TRUE;
    e.core.features.depthBiasClamp = VK_TRUE;
    e.core.features.fillModeNonSolid = VK_TRUE;
    e.core.features.pipelineStatisticsQuery = s.core.features.pipelineStatisticsQuery;
    e.core.features.sampleRateShading = VK_TRUE;
    e.core.features.samplerAnisotropy = s.core.features.samplerAnisotropy;
    e.core.features.shaderClipDistance = VK_TRUE;
    e.core.features.shaderCullDistance = VK_TRUE;
    e.core.features.textureCompressionBC = VK_TRUE;
    e.extDepthClipEnable.depthClipEnable = s.extDepthClipEnable.depthClipEnable;
    e.extHostQueryReset.hostQueryReset = VK_TRUE;
    e.core.features.occlusionQueryPrecise = VK_TRUE;
    e.core.features.independentBlend = VK_TRUE;
    e.core.features.multiViewport = s.core.features.multiViewport;
    e.core.features.fullDrawIndexUint32 = VK_TRUE;
    e.core.features.logicOp = s.core.features.logicOp;
    e.core.features.shaderImageGatherExtended = s.core.features.shaderImageGatherExtended;
    e.core.features.variableMultisampleRate = s.core.features.variableMultisampleRate;
    e.extTransformFeedback.transformFeedback = s.extTransformFeedback.transformFeedback;
    e.extTransformFeedback.geometryStreams = s.extTransformFeedback.geometryStreams;
    e.core.features.dualSrcBlend = s.core.features.dualSrcBlend;
    e.core.features.imageCubeArray = VK_TRUE;
    e.core.features.drawIndirectFirstInstance = VK_TRUE;
    e.core.features.fragmentStoresAndAtomics = VK_TRUE;
    e.core.features.multiDrawIndirect = VK_TRUE;
    e.core.features.shaderFloat64 = s.core.features.shaderFloat64;
    e.core.features.shaderInt64 = s.core.features.shaderInt64;
    e.core.features.shaderStorageImageReadWithoutFormat = s.core.features.shaderStorageImageReadWithoutFormat;
    e.core.features.tessellationShader = s.core.features.tessellationShader;
    e.core.features.vertexPipelineStoresAndAtomics = s.core.features.vertexPipelineStoresAndAtomics;
    return e;
  }

  static HRESULT CreateDevice12(IUnknown* pAdapter, D3D_FEATURE_LEVEL fl, REFIID riid, void** ppDevice) {
    if (ppDevice) *ppDevice = nullptr;
    if (fl < D3D_FEATURE_LEVEL_11_0)
      return E_INVALIDARG;
    if (fl > D3D_FEATURE_LEVEL_11_1) {
      Logger::warn(str::format("D3D12CreateDevice: feature level ", std::hex, fl, " is above what is offered (11.1)"));
      return E_INVALIDARG;
    }
    try {
      Com<IDXGIAdapter> adapter;
      if (pAdapter) {
        if (FAILED(pAdapter->QueryInterface(__uuidof(IDXGIAdapter), reinterpret_cast<void**>(&adapter))))
          return E_INVALIDARG;
      } else {
        Com<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
          return E_FAIL;
        Com<IDXGIAdapter1> a1;
        if (FAILED(factory->EnumAdapters1(0, &a1)))
          return E_FAIL;
        adapter = a1.ptr();
      }
      Com<IDXGIDXVKAdapter> vkAdapter;
      if (FAILED(adapter->QueryInterface(__uuidof(IDXGIDXVKAdapter), reinterpret_cast<void**>(&vkAdapter)))) {
        Logger::err("D3D12CreateDevice: the adapter is not DXVK's");
        return E_INVALIDARG;
      }
      Rc<DxvkAdapter> dxvkAdapter = vkAdapter->GetDXVKAdapter();
      Rc<DxvkInstance> instance = vkAdapter->GetDXVKInstance();
      if (!ppDevice)
        return S_FALSE;
      Rc<DxvkDevice> dev = dxvkAdapter->createDevice(instance, D3D12DeviceFeatures(dxvkAdapter));
      Com<D3D12Device> device = new D3D12Device(adapter.ptr(), instance, dxvkAdapter, dev, fl);
      return device->QueryInterface(riid, ppDevice);
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12CreateDevice: ", e.message()));
      return E_FAIL;
    }
  }

}

using namespace dxvk;

extern "C" {

  DLLEXPORT HRESULT __stdcall D3D12CreateDevice(IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel, REFIID riid, void** ppDevice) {
    return CreateDevice12(pAdapter, MinimumFeatureLevel, riid, ppDevice);
  }

  DLLEXPORT HRESULT __stdcall D3D12GetDebugInterface(REFIID riid, void** ppvDebug) {
    if (ppvDebug) *ppvDebug = nullptr;
    return E_NOINTERFACE;
  }

  DLLEXPORT HRESULT __stdcall D3D12EnableExperimentalFeatures(UINT, const IID*, void*, UINT*) {
    return E_NOINTERFACE;
  }

  DLLEXPORT HRESULT __stdcall D3D12GetInterface(REFCLSID, REFIID, void** ppv) {
    if (ppv) *ppv = nullptr;
    return E_NOINTERFACE;
  }

  DLLEXPORT HRESULT __stdcall D3D12SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC* pDesc,
      D3D_ROOT_SIGNATURE_VERSION Version, ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob) {
    if (ppErrorBlob) *ppErrorBlob = nullptr;
    if (!pDesc || !ppBlob) return E_INVALIDARG;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC v;
    v.Version = D3D_ROOT_SIGNATURE_VERSION_1_0;
    v.Desc_1_0 = *pDesc;
    return D3D12WriteRootSignature(v, ppBlob);
  }

  DLLEXPORT HRESULT __stdcall D3D12SerializeVersionedRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pDesc,
      ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob) {
    if (ppErrorBlob) *ppErrorBlob = nullptr;
    if (!pDesc || !ppBlob) return E_INVALIDARG;
    return D3D12WriteRootSignature(*pDesc, ppBlob);
  }

  DLLEXPORT HRESULT __stdcall D3D12CreateRootSignatureDeserializer(const void*, SIZE_T, REFIID, void** ppv) {
    if (ppv) *ppv = nullptr;
    Logger::warn("D3D12CreateRootSignatureDeserializer is not supported yet");
    return E_NOTIMPL;
  }

  DLLEXPORT HRESULT __stdcall D3D12CreateVersionedRootSignatureDeserializer(const void*, SIZE_T, REFIID, void** ppv) {
    if (ppv) *ppv = nullptr;
    Logger::warn("D3D12CreateVersionedRootSignatureDeserializer is not supported yet");
    return E_NOTIMPL;
  }

}
