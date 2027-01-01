// Proxima's Direct3D 12 front end (stage 77). Written for Proxima.
// Objects are thin: resources are DXVK buffers and images, command lists record
// closures that are played back on a DXVK context when a queue executes them.
#pragma once

#include "d3d12_include.h"
#include "../dxgi/dxgi_format.h"
#include "../dxgi/dxgi_interfaces.h"
#include "../util/com/com_private_data.h"
#include "../d3d11/d3d11_options.h"

#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace dxvk {

  class D3D12Device;
  class D3D12Resource;
  struct D3D12DxilLink;

  // ---------------------------------------------------------------- base
  template<typename Base>
  class D3D12Object : public ComObject<Base> {
  public:
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* pDataSize, void* pData) {
      return m_privateData.getData(guid, pDataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT DataSize, const void* pData) {
      return m_privateData.setData(guid, DataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* pData) {
      return m_privateData.setInterface(guid, pData);
    }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) { return S_OK; }
  protected:
    ComPrivateData m_privateData;
  };

  template<typename Base>
  class D3D12Child : public D3D12Object<Base> {
  public:
    explicit D3D12Child(D3D12Device* device) : m_device(device) { }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppvDevice);
    D3D12Device* device() const { return m_device; }
  protected:
    D3D12Device* m_device;
    HRESULT childQuery(REFIID riid, void** ppv, std::initializer_list<GUID> ids);
  };

  // ---------------------------------------------------------------- descriptors
  enum class D3D12DescType : uint32_t {
    None, Cbv, Srv, Uav, Sampler, Rtv, Dsv,
  };

  struct D3D12Descriptor {
    D3D12DescType      type = D3D12DescType::None;
    Rc<DxvkImageView>  image;
    Rc<DxvkBufferView> bufferView;
    Rc<DxvkSampler>    sampler;
    DxvkBufferSlice    slice;      // CBV, or the buffer behind a buffer view
    D3D12Resource*     resource = nullptr;
  };

  class D3D12DescriptorHeap : public D3D12Child<ID3D12DescriptorHeap> {
  public:
    D3D12DescriptorHeap(D3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC& desc);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    D3D12_DESCRIPTOR_HEAP_DESC* STDMETHODCALLTYPE GetDesc(D3D12_DESCRIPTOR_HEAP_DESC* ret) { *ret = m_desc; return ret; }
    D3D12_CPU_DESCRIPTOR_HANDLE* STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart(D3D12_CPU_DESCRIPTOR_HANDLE* ret) {
      ret->ptr = SIZE_T(m_descs.data()); return ret;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE* STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart(D3D12_GPU_DESCRIPTOR_HANDLE* ret) {
      // A shader visible heap's GPU handle is the same address as its CPU handle.
      ret->ptr = (m_desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ? UINT64(m_descs.data()) : 0;
      return ret;
    }
  private:
    D3D12_DESCRIPTOR_HEAP_DESC   m_desc;
    std::vector<D3D12Descriptor> m_descs;
  };

  inline D3D12Descriptor* DescFromCpu(D3D12_CPU_DESCRIPTOR_HANDLE h) { return reinterpret_cast<D3D12Descriptor*>(h.ptr); }
  inline D3D12Descriptor* DescFromGpu(D3D12_GPU_DESCRIPTOR_HANDLE h) { return reinterpret_cast<D3D12Descriptor*>(h.ptr); }

  // ---------------------------------------------------------------- resources
  class D3D12Resource : public D3D12Child<ID3D12Resource> {
  public:
    D3D12Resource(D3D12Device* device, const D3D12_HEAP_PROPERTIES& heap,
      D3D12_HEAP_FLAGS heapFlags, const D3D12_RESOURCE_DESC& desc);
    D3D12Resource(D3D12Device* device, const D3D12_RESOURCE_DESC& desc, Rc<DxvkImage> image); // swap chain buffer
    ~D3D12Resource();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    HRESULT STDMETHODCALLTYPE Map(UINT Subresource, const D3D12_RANGE* pReadRange, void** ppData);
    void STDMETHODCALLTYPE Unmap(UINT Subresource, const D3D12_RANGE* pWrittenRange) { }
    D3D12_RESOURCE_DESC* STDMETHODCALLTYPE GetDesc(D3D12_RESOURCE_DESC* ret) { *ret = m_desc; return ret; }
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() { return m_va; }
    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS* pHeapFlags);

    const D3D12_RESOURCE_DESC& desc() const { return m_desc; }
    const Rc<DxvkBuffer>& buffer() const { return m_buffer; }
    const Rc<DxvkImage>& image() const { return m_image; }
    bool isBuffer() const { return m_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER; }
    uint32_t mipLevels() const { return m_desc.MipLevels; }
    uint32_t layers() const { return m_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : m_desc.DepthOrArraySize; }
    VkImageSubresourceLayers subresourceLayers(UINT sub) const;
    VkFormat vkFormat() const { return m_format; }
  private:
    D3D12_HEAP_PROPERTIES m_heap = { };
    D3D12_HEAP_FLAGS      m_heapFlags = D3D12_HEAP_FLAG_NONE;
    D3D12_RESOURCE_DESC   m_desc;
    Rc<DxvkBuffer>        m_buffer;
    Rc<DxvkImage>         m_image;
    VkFormat              m_format = VK_FORMAT_UNDEFINED;
    UINT64                m_va = 0;
  };

  // ---------------------------------------------------------------- heaps (stage 79)
  // A heap keeps its description; a resource placed in it gets memory of its own.
  // D3D12 lets placed resources share memory (aliasing), and content is undefined
  // whenever that happens, so a resource with its own memory behaves as allowed;
  // it only uses more of it.
  class D3D12Heap : public D3D12Child<ID3D12Heap> {
  public:
    D3D12Heap(D3D12Device* device, const D3D12_HEAP_DESC& desc) : D3D12Child(device), m_desc(desc) { }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    D3D12_HEAP_DESC* STDMETHODCALLTYPE GetDesc(D3D12_HEAP_DESC* ret) { *ret = m_desc; return ret; }
    const D3D12_HEAP_DESC& desc() const { return m_desc; }
  private:
    D3D12_HEAP_DESC m_desc;
  };

  // A query heap is a row of DXVK queries (occlusion, timestamps, pipeline statistics).
  class D3D12QueryHeap : public D3D12Child<ID3D12QueryHeap> {
  public:
    D3D12QueryHeap(D3D12Device* device, const D3D12_QUERY_HEAP_DESC& desc);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    const D3D12_QUERY_HEAP_DESC& desc() const { return m_desc; }
    Rc<DxvkGpuQuery> query(UINT i) const { return i < m_queries.size() ? m_queries[i] : nullptr; }
    bool used(UINT i) const { return i < m_used.size() && m_used[i]; }
    void markUsed(UINT i) { if (i < m_used.size()) m_used[i] = true; }
  private:
    D3D12_QUERY_HEAP_DESC          m_desc;
    std::vector<Rc<DxvkGpuQuery>>  m_queries;
    std::vector<bool>              m_used;
  };

  // A command signature: what ExecuteIndirect finds at each step of its buffer.
  class D3D12CommandSignature : public D3D12Child<ID3D12CommandSignature> {
  public:
    D3D12CommandSignature(D3D12Device* device, const D3D12_COMMAND_SIGNATURE_DESC& desc);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    UINT stride = 0;
    std::vector<D3D12_INDIRECT_ARGUMENT_DESC> args;
    D3D12_INDIRECT_ARGUMENT_TYPE last = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    bool simple = false;      // one draw or dispatch and nothing else: the GPU can read it itself
  };

  // ---------------------------------------------------------------- root signature
  struct D3D12RootRange {
    D3D12_DESCRIPTOR_RANGE_TYPE type;
    UINT count, baseRegister, space, offset;   // offset into the table, resolved
  };

  struct D3D12RootParam {
    D3D12_ROOT_PARAMETER_TYPE type;
    D3D12_SHADER_VISIBILITY   visibility;
    UINT reg = 0, space = 0, num32 = 0;        // root constants and root descriptors
    std::vector<D3D12RootRange> ranges;        // tables
  };

  class D3D12RootSignature : public D3D12Child<ID3D12RootSignature> {
  public:
    D3D12RootSignature(D3D12Device* device, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    std::vector<D3D12RootParam> params;
    struct StaticSampler { UINT reg, space; D3D12_SHADER_VISIBILITY visibility; Rc<DxvkSampler> sampler; };
    std::vector<StaticSampler> samplers;
  };

  HRESULT D3D12ParseRootSignature(const void* blob, SIZE_T size, D3D12_VERSIONED_ROOT_SIGNATURE_DESC* out,
    std::vector<uint8_t>& storage);
  HRESULT D3D12WriteRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc, ID3DBlob** ppBlob);
  HRESULT D3D12CreateBlob(const void* data, size_t size, ID3DBlob** ppBlob);

  // ---------------------------------------------------------------- pipelines
  class D3D12PipelineState : public D3D12Child<ID3D12PipelineState> {
  public:
    D3D12PipelineState(D3D12Device* device) : D3D12Child(device) { }
    HRESULT init(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
    HRESULT init(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** ppBlob) { return E_NOTIMPL; }

    bool compute = false;
    Rc<DxvkShader> vs, ps, cs;
    uint32_t attrCount = 0, bindCount = 0;
    std::array<DxvkVertexAttribute, 32> attrs;
    std::array<DxvkVertexBinding, 32>   binds;
    DxvkInputAssemblyState ia;
    DxvkRasterizerState    rs;
    DxvkMultisampleState   ms;
    DxvkDepthStencilState  ds;
    DxvkLogicOpState       lo;
    DxvkDepthBias          depthBias = { };
    std::array<DxvkBlendMode, 8> blend;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE stripCut;
    Com<D3D12RootSignature, false> root;
  private:
    HRESULT compileShader(const D3D12_SHADER_BYTECODE& code, Rc<DxvkShader>& out, const char* name,
      const D3D12DxilLink* link = nullptr);
  };

  // ---------------------------------------------------------------- fences
  class D3D12Fence : public D3D12Child<ID3D12Fence> {
  public:
    D3D12Fence(D3D12Device* device, UINT64 value);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    UINT64 STDMETHODCALLTYPE GetCompletedValue() { return m_fence->value(); }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64 Value, HANDLE hEvent);
    HRESULT STDMETHODCALLTYPE Signal(UINT64 Value) { m_fence->signal(Value); return S_OK; }
    const Rc<sync::CallbackFence>& signal() const { return m_fence; }
  private:
    Rc<sync::CallbackFence> m_fence;
  };

  // ---------------------------------------------------------------- command recording
  struct D3D12ReplayState;
  using D3D12Cmd = std::function<void(D3D12ReplayState&)>;

  class D3D12CommandAllocator : public D3D12Child<ID3D12CommandAllocator> {
  public:
    D3D12CommandAllocator(D3D12Device* device, D3D12_COMMAND_LIST_TYPE type) : D3D12Child(device), m_type(type) { }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    HRESULT STDMETHODCALLTYPE Reset() { return S_OK; }
  private:
    D3D12_COMMAND_LIST_TYPE m_type;
  };

  class D3D12CommandList : public D3D12Child<ID3D12GraphicsCommandList4> {
  public:
    D3D12CommandList(D3D12Device* device, D3D12_COMMAND_LIST_TYPE type, ID3D12PipelineState* initial);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() { return m_type; }
    HRESULT STDMETHODCALLTYPE Close();
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator* pAllocator, ID3D12PipelineState* pInitialState);
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState* pPipelineState);
    void STDMETHODCALLTYPE DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation);
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation);
    void STDMETHODCALLTYPE Dispatch(UINT X, UINT Y, UINT Z);
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource* pDstBuffer, UINT64 DstOffset, ID3D12Resource* pSrcBuffer, UINT64 SrcOffset, UINT64 NumBytes);
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* pDst, UINT DstX, UINT DstY, UINT DstZ, const D3D12_TEXTURE_COPY_LOCATION* pSrc, const D3D12_BOX* pSrcBox);
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource* pDstResource, ID3D12Resource* pSrcResource);
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64, D3D12_TILE_COPY_FLAGS) { unsupported("CopyTiles"); }
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource* pDstResource, UINT DstSubresource, ID3D12Resource* pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format);
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology);
    void STDMETHODCALLTYPE RSSetViewports(UINT NumViewports, const D3D12_VIEWPORT* pViewports);
    void STDMETHODCALLTYPE RSSetScissorRects(UINT NumRects, const D3D12_RECT* pRects);
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT BlendFactor[4]);
    void STDMETHODCALLTYPE OMSetStencilRef(UINT StencilRef);
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState* pPipelineState);
    void STDMETHODCALLTYPE ResourceBarrier(UINT NumBarriers, const D3D12_RESOURCE_BARRIER* pBarriers) { }
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList* pCommandList);
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT NumDescriptorHeaps, ID3D12DescriptorHeap* const* ppDescriptorHeaps) { }
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature* pRootSignature);
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature* pRootSignature);
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) { setTable(true, RootParameterIndex, BaseDescriptor); }
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) { setTable(false, RootParameterIndex, BaseDescriptor); }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) { setConstants(true, RootParameterIndex, 1, &SrcData, DestOffsetIn32BitValues); }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) { setConstants(false, RootParameterIndex, 1, &SrcData, DestOffsetIn32BitValues); }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void* pSrcData, UINT DestOffsetIn32BitValues) { setConstants(true, RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues); }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void* pSrcData, UINT DestOffsetIn32BitValues) { setConstants(false, RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues); }
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(true, RootParameterIndex, BufferLocation, true); }
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(false, RootParameterIndex, BufferLocation, true); }
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(true, RootParameterIndex, BufferLocation, false); }
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(false, RootParameterIndex, BufferLocation, false); }
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(true, RootParameterIndex, BufferLocation, false); }
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) { setRootView(false, RootParameterIndex, BufferLocation, false); }
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* pView);
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW* pViews);
    void STDMETHODCALLTYPE SOSetTargets(UINT, UINT, const D3D12_STREAM_OUTPUT_BUFFER_VIEW*) { unsupported("SOSetTargets"); }
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT NumRenderTargetDescriptors, const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors, BOOL RTsSingleHandleToDescriptorRange, const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencilDescriptor);
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView, D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth, UINT8 Stencil, UINT NumRects, const D3D12_RECT* pRects);
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView, const FLOAT ColorRGBA[4], UINT NumRects, const D3D12_RECT* pRects);
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource*, const UINT Values[4], UINT, const D3D12_RECT*);
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource*, const FLOAT Values[4], UINT, const D3D12_RECT*);
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource*, const D3D12_DISCARD_REGION*) { }
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index);
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index);
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type, UINT StartIndex, UINT NumQueries, ID3D12Resource* pDestinationBuffer, UINT64 AlignedDestinationBufferOffset);
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource*, UINT64, D3D12_PREDICATION_OP) { }
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) { }
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) { }
    void STDMETHODCALLTYPE EndEvent() { }
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature* pCommandSignature, UINT MaxCommandCount, ID3D12Resource* pArgumentBuffer, UINT64 ArgumentBufferOffset, ID3D12Resource* pCountBuffer, UINT64 CountBufferOffset);
    // ID3D12GraphicsCommandList1 .. 4 (stage 79)
    void STDMETHODCALLTYPE AtomicCopyBufferUINT(ID3D12Resource* pDst, UINT64 DstOffset, ID3D12Resource* pSrc, UINT64 SrcOffset, UINT, ID3D12Resource* const*, const D3D12_SUBRESOURCE_RANGE_UINT64*) { CopyBufferRegion(pDst, DstOffset, pSrc, SrcOffset, 4); }
    void STDMETHODCALLTYPE AtomicCopyBufferUINT64(ID3D12Resource* pDst, UINT64 DstOffset, ID3D12Resource* pSrc, UINT64 SrcOffset, UINT, ID3D12Resource* const*, const D3D12_SUBRESOURCE_RANGE_UINT64*) { CopyBufferRegion(pDst, DstOffset, pSrc, SrcOffset, 8); }
    void STDMETHODCALLTYPE OMSetDepthBounds(FLOAT Min, FLOAT Max);
    void STDMETHODCALLTYPE SetSamplePositions(UINT, UINT, D3D12_SAMPLE_POSITION*) { unsupported("SetSamplePositions"); }
    void STDMETHODCALLTYPE ResolveSubresourceRegion(ID3D12Resource* pDst, UINT DstSub, UINT DstX, UINT DstY, ID3D12Resource* pSrc, UINT SrcSub, D3D12_RECT* pSrcRect, DXGI_FORMAT Format, D3D12_RESOLVE_MODE Mode);
    void STDMETHODCALLTYPE SetViewInstanceMask(UINT) { }
    void STDMETHODCALLTYPE WriteBufferImmediate(UINT Count, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* pParams, const D3D12_WRITEBUFFERIMMEDIATE_MODE* pModes);
    void STDMETHODCALLTYPE SetProtectedResourceSession(ID3D12ProtectedResourceSession*) { }
    void STDMETHODCALLTYPE BeginRenderPass(UINT NumRenderTargets, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* pRenderTargets, const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* pDepthStencil, D3D12_RENDER_PASS_FLAGS Flags);
    void STDMETHODCALLTYPE EndRenderPass();
    void STDMETHODCALLTYPE InitializeMetaCommand(ID3D12MetaCommand*, const void*, SIZE_T) { unsupported("meta commands"); }
    void STDMETHODCALLTYPE ExecuteMetaCommand(ID3D12MetaCommand*, const void*, SIZE_T) { unsupported("meta commands"); }
    void STDMETHODCALLTYPE BuildRaytracingAccelerationStructure(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC*, UINT, const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC*) { unsupported("ray tracing"); }
    void STDMETHODCALLTYPE EmitRaytracingAccelerationStructurePostbuildInfo(const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC*, UINT, const D3D12_GPU_VIRTUAL_ADDRESS*) { unsupported("ray tracing"); }
    void STDMETHODCALLTYPE CopyRaytracingAccelerationStructure(D3D12_GPU_VIRTUAL_ADDRESS, D3D12_GPU_VIRTUAL_ADDRESS, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE) { unsupported("ray tracing"); }
    void STDMETHODCALLTYPE SetPipelineState1(ID3D12StateObject*) { unsupported("ray tracing"); }
    void STDMETHODCALLTYPE DispatchRays(const D3D12_DISPATCH_RAYS_DESC*) { unsupported("ray tracing"); }

    const std::vector<D3D12Cmd>& commands() const { return m_cmds; }
    bool closed() const { return m_closed; }
  private:
    D3D12_COMMAND_LIST_TYPE m_type;
    std::vector<D3D12Cmd>   m_cmds;
    bool                    m_closed = false;
    UINT                    m_viewportCount = 0, m_scissorCount = 0;
    std::array<VkViewport, 16> m_viewports;
    std::array<VkRect2D, 16>   m_scissors;
    void recordViewports();
    void record(D3D12Cmd&& cmd) { m_cmds.push_back(std::move(cmd)); }
    void setTable(bool compute, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE base);
    void setConstants(bool compute, UINT index, UINT count, const void* data, UINT offset);
    void setRootView(bool compute, UINT index, D3D12_GPU_VIRTUAL_ADDRESS va, bool cbv);
    void unsupported(const char* what);
    struct PendingResolve { Com<D3D12Resource, false> src, dst; UINT srcSub, dstSub; DXGI_FORMAT format; };
    std::vector<PendingResolve> m_rpResolves;   // done when the render pass ends
  };

  // ---------------------------------------------------------------- queue
  class D3D12CommandQueue;

  class D3D12SwapChainFactory : public IWineDXGISwapChainFactory {
  public:
    explicit D3D12SwapChainFactory(D3D12CommandQueue* queue) : m_queue(queue) { }
    ULONG STDMETHODCALLTYPE AddRef();
    ULONG STDMETHODCALLTYPE Release();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IDXGIFactory* pFactory, HWND hWnd,
      const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
      IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain);
  private:
    D3D12CommandQueue* m_queue;
  };

  class D3D12CommandQueue : public D3D12Child<ID3D12CommandQueue> {
  public:
    D3D12CommandQueue(D3D12Device* device, const D3D12_COMMAND_QUEUE_DESC& desc);
    ~D3D12CommandQueue();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*, const UINT*, D3D12_TILE_MAPPING_FLAGS) { }
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) { }
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists);
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) { }
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) { }
    void STDMETHODCALLTYPE EndEvent() { }
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* pFence, UINT64 Value);
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* pFence, UINT64 Value);
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* pFrequency);
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* pGpuTimestamp, UINT64* pCpuTimestamp);
    D3D12_COMMAND_QUEUE_DESC* STDMETHODCALLTYPE GetDesc(D3D12_COMMAND_QUEUE_DESC* ret) { *ret = m_desc; return ret; }

    // Used by the swap chain: finish recording and hand the work to the device.
    void flush();
    std::mutex& lock() { return m_mutex; }
  private:
    D3D12_COMMAND_QUEUE_DESC m_desc;
    Rc<DxvkContext>          m_context;
    D3D12ReplayState*        m_state;
    bool                     m_recording = false;
    std::mutex               m_mutex;
    D3D12SwapChainFactory    m_factory;
    void begin();
  };

  // ---------------------------------------------------------------- device
  class D3D12Device : public D3D12Object<ID3D12Device5> {
  public:
    D3D12Device(IDXGIAdapter* adapter, const Rc<DxvkInstance>& instance,
      const Rc<DxvkAdapter>& dxvkAdapter, const Rc<DxvkDevice>& device, D3D_FEATURE_LEVEL fl);
    ~D3D12Device();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv);
    UINT STDMETHODCALLTYPE GetNodeCount() { return 1; }
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppCommandQueue);
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** ppCommandAllocator);
    HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator* pCommandAllocator, ID3D12PipelineState* pInitialState, REFIID riid, void** ppCommandList);
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize);
    HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* pDescriptorHeapDesc, REFIID riid, void** ppvHeap);
    UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) { return sizeof(D3D12Descriptor); }
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT nodeMask, const void* pBlobWithRootSignature, SIZE_T blobLengthInBytes, REFIID riid, void** ppvRootSignature);
    void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource* pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource* pResource, ID3D12Resource* pCounterResource, const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource* pResource, const D3D12_RENDER_TARGET_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource* pResource, const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void STDMETHODCALLTYPE CopyDescriptors(UINT NumDestDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* pDestDescriptorRangeStarts, const UINT* pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* pSrcDescriptorRangeStarts, const UINT* pSrcDescriptorRangeSizes, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);
    void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT NumDescriptors, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart, D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);
    D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE GetResourceAllocationInfo(D3D12_RESOURCE_ALLOCATION_INFO* ret, UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC* pResourceDescs);
    D3D12_HEAP_PROPERTIES* STDMETHODCALLTYPE GetCustomHeapProperties(D3D12_HEAP_PROPERTIES* ret, UINT nodeMask, D3D12_HEAP_TYPE heapType);
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags, const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialResourceState, const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riidResource, void** ppvResource);
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap);
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap* pHeap, UINT64 HeapOffset, const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riid, void** ppvResource);
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**) { return notImpl("CreateReservedResource"); }
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild*, const SECURITY_ATTRIBUTES*, DWORD, LPCWSTR, HANDLE*) { return notImpl("CreateSharedHandle"); }
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE, REFIID, void**) { return notImpl("OpenSharedHandle"); }
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR, DWORD, HANDLE*) { return notImpl("OpenSharedHandleByName"); }
    HRESULT STDMETHODCALLTYPE MakeResident(UINT, ID3D12Pageable* const*) { return S_OK; }
    HRESULT STDMETHODCALLTYPE Evict(UINT, ID3D12Pageable* const*) { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 InitialValue, D3D12_FENCE_FLAGS Flags, REFIID riid, void** ppFence);
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() { return m_dxvkDevice->getDeviceStatus() == VK_SUCCESS ? S_OK : DXGI_ERROR_DEVICE_HUNG; }
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC* pResourceDesc, UINT FirstSubresource, UINT NumSubresources, UINT64 BaseOffset, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts, UINT* pNumRows, UINT64* pRowSizeInBytes, UINT64* pTotalBytes);
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap);
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL) { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* pDesc, ID3D12RootSignature* pRootSignature, REFIID riid, void** ppvCommandSignature);
    void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource*, UINT* pNumTiles, D3D12_PACKED_MIP_INFO*, D3D12_TILE_SHAPE*, UINT* pNumSubresourceTilings, UINT, D3D12_SUBRESOURCE_TILING*) {
      if (pNumTiles) *pNumTiles = 0;
      if (pNumSubresourceTilings) *pNumSubresourceTilings = 0;
    }
    LUID* STDMETHODCALLTYPE GetAdapterLuid(LUID* ret);
    // ID3D12Device1 .. 5 (stage 79)
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void*, SIZE_T, REFIID, void** pp) { if (pp) *pp = nullptr; return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence* const* ppFences, const UINT64* pFenceValues, UINT NumFences, D3D12_MULTIPLE_FENCE_WAIT_FLAGS Flags, HANDLE hEvent);
    HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT, ID3D12Pageable* const*, const D3D12_RESIDENCY_PRIORITY*) { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, REFIID riid, void** ppPipelineState);
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void*, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("OpenExistingHeapFromAddress"); }
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("OpenExistingHeapFromFileMapping"); }
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence* pFence, UINT64 Value);
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE type, D3D12_COMMAND_LIST_FLAGS, REFIID riid, void** ppCommandList);
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("protected sessions"); }
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES* pHeap, D3D12_HEAP_FLAGS Flags, const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES State, const D3D12_CLEAR_VALUE* pClear, ID3D12ProtectedResourceSession*, REFIID riid, void** pp) {
      return CreateCommittedResource(pHeap, Flags, pDesc, State, pClear, riid, pp);
    }
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC* pDesc, ID3D12ProtectedResourceSession*, REFIID riid, void** pp) { return CreateHeap(pDesc, riid, pp); }
    HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("CreateReservedResource1"); }
    D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE GetResourceAllocationInfo1(D3D12_RESOURCE_ALLOCATION_INFO* ret, UINT visibleMask, UINT num, const D3D12_RESOURCE_DESC* pDescs, D3D12_RESOURCE_ALLOCATION_INFO1* pInfo1);
    HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner*, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("lifetime trackers"); }
    void STDMETHODCALLTYPE RemoveDevice() { }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT* pNum, D3D12_META_COMMAND_DESC*) { if (pNum) *pNum = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID, D3D12_META_COMMAND_PARAMETER_STAGE, UINT*, UINT*, D3D12_META_COMMAND_PARAMETER_DESC*) { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID, UINT, const void*, SIZE_T, REFIID, void** pp) { if (pp) *pp = nullptr; return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC*, REFIID, void** pp) { if (pp) *pp = nullptr; return notImpl("ray tracing state objects"); }
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS*, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* pInfo) { if (pInfo) *pInfo = { }; }
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER*) { return D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE; }

    // Our own helpers
    const Rc<DxvkDevice>& dxvk() const { return m_dxvkDevice; }
    DXGI_VK_FORMAT_INFO lookupFormat(DXGI_FORMAT format, DXGI_VK_FORMAT_MODE mode) const { return m_formats.GetFormatInfo(format, mode); }
    IDXGIAdapter* adapter() const { return m_adapter.ptr(); }
    UINT64 allocVa(UINT64 size, D3D12Resource* res);
    void freeVa(UINT64 va);
    D3D12Resource* findVa(UINT64 va, UINT64* offset);
    DxvkBufferSlice sliceVa(UINT64 va, UINT64 size);
    // Work recorded outside a command list (first use of new images)
    void initImage(const Rc<DxvkImage>& image);
    void flushInit();
    const DxbcOptions& dxbcOptions() const { return m_dxbcOptions; }
    Rc<DxvkSampler> createSampler(const D3D12_SAMPLER_DESC& desc);
    uint64_t timestampFrequency() const;
    bool indirectCount() const { return m_dxvkDevice->extensions().khrDrawIndirectCount; }
  private:
    Com<IDXGIAdapter>   m_adapter;
    Rc<DxvkInstance>    m_instance;
    Rc<DxvkAdapter>     m_dxvkAdapter;
    Rc<DxvkDevice>      m_dxvkDevice;
    D3D_FEATURE_LEVEL   m_featureLevel;
    DXGIVkFormatTable   m_formats;
    DxbcOptions         m_dxbcOptions;
    std::mutex          m_vaMutex;
    std::map<UINT64, std::pair<UINT64, D3D12Resource*>> m_vaMap;
    UINT64              m_vaNext = 0x100000000ull;
    std::mutex          m_initMutex;
    Rc<DxvkContext>     m_initContext;
    bool                m_initPending = false;
    HRESULT notImpl(const char* what);
  };

  template<typename Base>
  HRESULT STDMETHODCALLTYPE D3D12Child<Base>::GetDevice(REFIID riid, void** ppvDevice) {
    return m_device->QueryInterface(riid, ppvDevice);
  }

  template<typename Base>
  HRESULT D3D12Child<Base>::childQuery(REFIID riid, void** ppv, std::initializer_list<GUID> ids) {
    if (!ppv)
      return E_POINTER;
    *ppv = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild)) {
      *ppv = ref(this);
      return S_OK;
    }
    for (const GUID& id : ids) {
      if (riid == id) {
        *ppv = ref(this);
        return S_OK;
      }
    }
    return E_NOINTERFACE;
  }

  // Mappings between D3D12 and Vulkan enums (D3D12's values match D3D11's).
  VkCompareOp           D3D12CompareOp(D3D12_COMPARISON_FUNC f);
  VkSamplerAddressMode  D3D12AddressMode(D3D12_TEXTURE_ADDRESS_MODE m);
  VkBlendFactor         D3D12BlendFactor(D3D12_BLEND b, bool alpha);
  VkBlendOp             D3D12BlendOp(D3D12_BLEND_OP o);
  VkStencilOp           D3D12StencilOp(D3D12_STENCIL_OP o);
  VkLogicOp             D3D12LogicOp(D3D12_LOGIC_OP o);
  VkPrimitiveTopology   D3D12Topology(D3D12_PRIMITIVE_TOPOLOGY t, uint32_t* patchPoints);

}
