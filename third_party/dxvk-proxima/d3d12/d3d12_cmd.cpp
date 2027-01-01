// Proxima's Direct3D 12: command lists (recorded closures), their playback, and queues.
// Written for Proxima on DXVK's back end (zlib licence).
#include "d3d12_objects.h"
#include "d3d12_swapchain.h"

#include "../dxbc/dxbc_util.h"
#include "../dxvk/dxvk_format.h"

#include <cstring>

namespace dxvk {

  // ================================================================ playback state
  struct D3D12RootArgs {
    D3D12_GPU_DESCRIPTOR_HANDLE table[64];
    DxvkBufferSlice             view[64];
    Rc<DxvkBufferView>          rootView[64];
    uint32_t                    consts[64][64];
    bool                        constDirty[64];
  };

  struct D3D12ReplayState {
    D3D12Device*         device = nullptr;
    DxvkContext*         ctx = nullptr;
    D3D12RootSignature*  root[2] = { };
    D3D12PipelineState*  pso = nullptr;
    bool                 psoDirty = true;
    D3D12RootArgs        args[2];
    Rc<DxvkBuffer>       constBuf[2][64];
    uint32_t             vbStride[32] = { };
    D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool                 iaDirty = true;
    bool                 logged = false;
    Rc<DxvkBuffer>       staging;          // stage 79: what the CPU reads back (indirect arguments)
    VkDeviceSize         stagingSize = 0;

    // everything recorded so far, done: the CPU can look at the results
    void finishAll() {
      ctx->flushCommandList();
      device->dxvk()->waitForIdle();
    }
    const uint8_t* readBack(const DxvkBufferSlice& src, VkDeviceSize size) {
      if (size > stagingSize) {
        DxvkBufferCreateInfo info;
        info.size = std::max<VkDeviceSize>(align(size, 65536), 65536);
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
        info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        staging = device->dxvk()->createBuffer(info,
          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        stagingSize = info.size;
      }
      ctx->copyBuffer(staging, 0, src.buffer(), src.offset(), size);
      finishAll();
      return static_cast<const uint8_t*>(staging->mapPtr(0));
    }

    void reset() {
      root[0] = root[1] = nullptr;
      pso = nullptr;
      psoDirty = true;
      iaDirty = true;
      topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
      std::memset(vbStride, 0, sizeof(vbStride));
      for (auto& a : args) {
        for (auto& t : a.table) t.ptr = 0;
        for (auto& v : a.view) v = DxvkBufferSlice();
        for (auto& v : a.rootView) v = nullptr;
        std::memset(a.constDirty, 1, sizeof(a.constDirty));
      }
    }

    Rc<DxvkBuffer>& constBuffer(int c, UINT i) {
      if (constBuf[c][i] == nullptr) {
        DxvkBufferCreateInfo info;
        info.size = 256;
        info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        info.stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        info.access = VK_ACCESS_UNIFORM_READ_BIT;
        constBuf[c][i] = device->dxvk()->createBuffer(info,
          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      }
      return constBuf[c][i];
    }

    static bool visible(D3D12_SHADER_VISIBILITY v, DxbcProgramType stage) {
      if (v == D3D12_SHADER_VISIBILITY_ALL) return true;
      switch (stage) {
        case DxbcProgramType::VertexShader: return v == D3D12_SHADER_VISIBILITY_VERTEX;
        case DxbcProgramType::PixelShader:  return v == D3D12_SHADER_VISIBILITY_PIXEL;
        default: return false;
      }
    }

    // Root constants get a fresh slice of a small buffer each time they change.
    void uploadConstants(int c, UINT i, const D3D12RootParam& p) {
      if (!args[c].constDirty[i])
        return;
      Rc<DxvkBuffer>& buf = constBuffer(c, i);
      DxvkBufferSliceHandle slice = buf->allocSlice();
      std::memset(slice.mapPtr, 0, 256);
      std::memcpy(slice.mapPtr, args[c].consts[i], std::min<UINT>(p.num32, 64) * 4);
      ctx->invalidateBuffer(buf, slice);
      args[c].constDirty[i] = false;
    }

    void bindStage(int c, DxbcProgramType stage) {
      D3D12RootSignature* rs = root[c];
      if (!rs) return;
      for (UINT i = 0; i < rs->params.size(); i++) {
        const D3D12RootParam& p = rs->params[i];
        if (!visible(p.visibility, stage) && c == 0)
          continue;
        switch (p.type) {
          case D3D12_ROOT_PARAMETER_TYPE_CBV:
            ctx->bindResourceBuffer(computeConstantBufferBinding(stage, p.reg), args[c].view[i]);
            break;
          case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            ctx->bindResourceBuffer(computeConstantBufferBinding(stage, p.reg), DxvkBufferSlice(constBuffer(c, i)));
            break;
          case D3D12_ROOT_PARAMETER_TYPE_SRV:
            if (p.reg < DxbcResourceBindingCount)
              ctx->bindResourceView(computeSrvBinding(stage, p.reg), nullptr, args[c].rootView[i]);
            break;
          case D3D12_ROOT_PARAMETER_TYPE_UAV:
            if (p.reg < DxbcUavBindingCount)
              ctx->bindResourceView(computeUavBinding(stage, p.reg), nullptr, args[c].rootView[i]);
            break;
          case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            D3D12Descriptor* base = DescFromGpu(args[c].table[i]);
            if (!base) break;
            for (const D3D12RootRange& r : p.ranges) {
              UINT limit;
              switch (r.type) {
                case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:     limit = DxbcConstBufBindingCount; break;
                case D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER: limit = DxbcSamplerBindingCount; break;
                case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:     limit = DxbcUavBindingCount; break;
                default:                                  limit = DxbcResourceBindingCount; break;
              }
              if (r.baseRegister >= limit) continue;
              UINT n = std::min(r.count, limit - r.baseRegister);
              for (UINT k = 0; k < n; k++) {
                const D3D12Descriptor& d = base[r.offset + k];
                UINT reg = r.baseRegister + k;
                switch (r.type) {
                  case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
                    ctx->bindResourceBuffer(computeConstantBufferBinding(stage, reg), d.slice); break;
                  case D3D12_DESCRIPTOR_RANGE_TYPE_SRV:
                    ctx->bindResourceView(computeSrvBinding(stage, reg), d.image, d.bufferView); break;
                  case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
                    ctx->bindResourceView(computeUavBinding(stage, reg), d.image, d.bufferView); break;
                  case D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER:
                    ctx->bindResourceSampler(computeSamplerBinding(stage, reg), d.sampler); break;
                }
              }
            }
          } break;
        }
      }
      for (const auto& s : rs->samplers) {
        if ((c == 1 || visible(s.visibility, stage)) && s.reg < DxbcSamplerBindingCount)
          ctx->bindResourceSampler(computeSamplerBinding(stage, s.reg), s.sampler);
      }
    }

    void flushConstants(int c) {
      D3D12RootSignature* rs = root[c];
      if (!rs) return;
      for (UINT i = 0; i < rs->params.size(); i++) {
        if (rs->params[i].type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
          uploadConstants(c, i, rs->params[i]);
      }
    }

    bool prepareDraw() {
      if (!pso || pso->compute)
        return false;
      if (psoDirty) {
        ctx->bindShader(VK_SHADER_STAGE_VERTEX_BIT, pso->vs);
        ctx->bindShader(VK_SHADER_STAGE_FRAGMENT_BIT, pso->ps);
        ctx->bindShader(VK_SHADER_STAGE_GEOMETRY_BIT, nullptr);
        ctx->bindShader(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, nullptr);
        ctx->bindShader(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, nullptr);
        ctx->setInputLayout(pso->attrCount, pso->attrs.data(), pso->bindCount, pso->binds.data());
        ctx->setRasterizerState(pso->rs);
        ctx->setMultisampleState(pso->ms);
        ctx->setDepthStencilState(pso->ds);
        ctx->setLogicOpState(pso->lo);
        for (uint32_t i = 0; i < 8; i++)
          ctx->setBlendMode(i, pso->blend[i]);
        ctx->setDepthBias(pso->depthBias);
        psoDirty = false;
        iaDirty = true;
      }
      if (iaDirty) {
        DxvkInputAssemblyState ia = pso->ia;
        ia.primitiveTopology = D3D12Topology(topology, &ia.patchVertexCount);
        ctx->setInputAssemblyState(ia);
        iaDirty = false;
      }
      flushConstants(0);
      bindStage(0, DxbcProgramType::VertexShader);
      bindStage(0, DxbcProgramType::PixelShader);
      return true;
    }

    bool prepareDispatch() {
      if (!pso || !pso->compute)
        return false;
      if (psoDirty) {
        ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, pso->cs);
        psoDirty = false;
      }
      flushConstants(1);
      bindStage(1, DxbcProgramType::ComputeShader);
      return true;
    }
  };

  // ================================================================ command lists
  D3D12CommandList::D3D12CommandList(D3D12Device* device, D3D12_COMMAND_LIST_TYPE type, ID3D12PipelineState* initial)
  : D3D12Child(device), m_type(type) {
    if (initial)
      SetPipelineState(initial);
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandList::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12CommandList), __uuidof(ID3D12GraphicsCommandList),
      __uuidof(ID3D12GraphicsCommandList1), __uuidof(ID3D12GraphicsCommandList2), __uuidof(ID3D12GraphicsCommandList3),
      __uuidof(ID3D12GraphicsCommandList4) });
  }

  void D3D12CommandList::unsupported(const char* what) {
    Logger::warn(str::format("D3D12: ", what, " is not supported yet"));
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandList::Close() {
    m_closed = true;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandList::Reset(ID3D12CommandAllocator*, ID3D12PipelineState* pInitialState) {
    m_cmds.clear();
    m_closed = false;
    m_viewportCount = m_scissorCount = 0;
    if (pInitialState)
      SetPipelineState(pInitialState);
    return S_OK;
  }

  void STDMETHODCALLTYPE D3D12CommandList::ClearState(ID3D12PipelineState* pPipelineState) {
    record([] (D3D12ReplayState& s) { s.reset(); });
    if (pPipelineState)
      SetPipelineState(pPipelineState);
  }

  void STDMETHODCALLTYPE D3D12CommandList::SetPipelineState(ID3D12PipelineState* pPipelineState) {
    Com<D3D12PipelineState> pso = static_cast<D3D12PipelineState*>(pPipelineState);
    record([pso] (D3D12ReplayState& s) {
      s.pso = pso.ptr();
      s.psoDirty = true;
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::SetComputeRootSignature(ID3D12RootSignature* p) {
    Com<D3D12RootSignature> rs = static_cast<D3D12RootSignature*>(p);
    record([rs] (D3D12ReplayState& s) {
      s.root[1] = rs.ptr();
      std::memset(s.args[1].constDirty, 1, sizeof(s.args[1].constDirty));
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::SetGraphicsRootSignature(ID3D12RootSignature* p) {
    Com<D3D12RootSignature> rs = static_cast<D3D12RootSignature*>(p);
    record([rs] (D3D12ReplayState& s) {
      s.root[0] = rs.ptr();
      std::memset(s.args[0].constDirty, 1, sizeof(s.args[0].constDirty));
    });
  }

  void D3D12CommandList::setTable(bool compute, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE base) {
    if (index >= 64) return;
    int c = compute ? 1 : 0;
    record([c, index, base] (D3D12ReplayState& s) { s.args[c].table[index] = base; });
  }

  void D3D12CommandList::setConstants(bool compute, UINT index, UINT count, const void* data, UINT offset) {
    if (index >= 64 || offset >= 64) return;
    count = std::min(count, 64 - offset);
    int c = compute ? 1 : 0;
    std::array<uint32_t, 64> values;
    std::memcpy(values.data(), data, count * 4);
    record([c, index, count, offset, values] (D3D12ReplayState& s) {
      std::memcpy(&s.args[c].consts[index][offset], values.data(), count * 4);
      s.args[c].constDirty[index] = true;
    });
  }

  void D3D12CommandList::setRootView(bool compute, UINT index, D3D12_GPU_VIRTUAL_ADDRESS va, bool cbv) {
    if (index >= 64) return;
    int c = compute ? 1 : 0;
    DxvkBufferSlice slice = m_device->sliceVa(va, cbv ? 65536 : 0);
    Rc<DxvkBufferView> view;
    if (!cbv && slice.defined()) {
      // Root SRVs and UAVs are raw or structured buffers: a 32-bit view from the address on.
      DxvkBufferViewCreateInfo v;
      v.format = VK_FORMAT_R32_UINT;
      v.rangeOffset = slice.offset();
      v.rangeLength = slice.length() & ~VkDeviceSize(3);
      if (v.rangeLength)
        view = m_device->dxvk()->createBufferView(slice.buffer(), v);
    }
    record([c, index, slice, view] (D3D12ReplayState& s) {
      s.args[c].view[index] = slice;
      s.args[c].rootView[index] = view;
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::DrawInstanced(UINT count, UINT instances, UINT first, UINT firstInstance) {
    record([=] (D3D12ReplayState& s) {
      if (s.prepareDraw())
        s.ctx->draw(count, instances, first, firstInstance);
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::DrawIndexedInstanced(UINT count, UINT instances, UINT first, INT baseVertex, UINT firstInstance) {
    record([=] (D3D12ReplayState& s) {
      if (s.prepareDraw())
        s.ctx->drawIndexed(count, instances, first, baseVertex, firstInstance);
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::Dispatch(UINT x, UINT y, UINT z) {
    record([=] (D3D12ReplayState& s) {
      if (s.prepareDispatch())
        s.ctx->dispatch(x, y, z);
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::CopyBufferRegion(ID3D12Resource* pDst, UINT64 dstOff, ID3D12Resource* pSrc, UINT64 srcOff, UINT64 n) {
    Rc<DxvkBuffer> dst = static_cast<D3D12Resource*>(pDst)->buffer();
    Rc<DxvkBuffer> src = static_cast<D3D12Resource*>(pSrc)->buffer();
    if (dst == nullptr || src == nullptr) return;
    record([=] (D3D12ReplayState& s) { s.ctx->copyBuffer(dst, dstOff, src, srcOff, n); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* pDst, UINT dx, UINT dy, UINT dz,
      const D3D12_TEXTURE_COPY_LOCATION* pSrc, const D3D12_BOX* box) {
    auto* dr = static_cast<D3D12Resource*>(pDst->pResource);
    auto* sr = static_cast<D3D12Resource*>(pSrc->pResource);
    if (!dr || !sr) return;
    bool dstBuf = pDst->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    bool srcBuf = pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;

    if (!dstBuf && srcBuf) {
      const D3D12_SUBRESOURCE_FOOTPRINT& f = pSrc->PlacedFootprint.Footprint;
      Rc<DxvkImage> img = dr->image();
      VkImageSubresourceLayers layers = dr->subresourceLayers(pDst->SubresourceIndex);
      const DxvkFormatInfo* fi = imageFormatInfo(img->info().format);
      UINT bw = fi->blockSize.width, bh = fi->blockSize.height;
      UINT64 offset = pSrc->PlacedFootprint.Offset;
      VkExtent3D extent = { f.Width, f.Height, f.Depth };
      if (box) {
        offset += UINT64(box->front) * f.RowPitch * ((f.Height + bh - 1) / bh)
                + UINT64(box->top / bh) * f.RowPitch + UINT64(box->left / bw) * fi->elementSize;
        extent = { box->right - box->left, box->bottom - box->top, box->back - box->front };
      }
      VkExtent3D mipExt = img->mipLevelExtent(layers.mipLevel);
      extent.width = std::min(extent.width, mipExt.width - dx);
      extent.height = std::min(extent.height, mipExt.height - dy);
      extent.depth = std::min(extent.depth, mipExt.depth - dz);
      Rc<DxvkBuffer> buf = sr->buffer();
      UINT64 rowPitch = f.RowPitch, slicePitch = UINT64(f.RowPitch) * ((f.Height + bh - 1) / bh);
      record([=] (D3D12ReplayState& s) {
        s.ctx->copyBufferToImage(img, layers, VkOffset3D { int32_t(dx), int32_t(dy), int32_t(dz) }, extent,
          buf, offset, rowPitch, slicePitch);
      });
    } else if (dstBuf && !srcBuf) {
      const D3D12_SUBRESOURCE_FOOTPRINT& f = pDst->PlacedFootprint.Footprint;
      Rc<DxvkImage> img = sr->image();
      VkImageSubresourceLayers layers = sr->subresourceLayers(pSrc->SubresourceIndex);
      const DxvkFormatInfo* fi = imageFormatInfo(img->info().format);
      UINT bw = fi->blockSize.width, bh = fi->blockSize.height;
      VkOffset3D so = { 0, 0, 0 };
      VkExtent3D extent = img->mipLevelExtent(layers.mipLevel);
      if (box) {
        so = { int32_t(box->left), int32_t(box->top), int32_t(box->front) };
        extent = { box->right - box->left, box->bottom - box->top, box->back - box->front };
      }
      UINT64 offset = pDst->PlacedFootprint.Offset + UINT64(dz) * f.RowPitch * ((f.Height + bh - 1) / bh)
                    + UINT64(dy / bh) * f.RowPitch + UINT64(dx / bw) * fi->elementSize;
      Rc<DxvkBuffer> buf = dr->buffer();
      UINT64 rowPitch = f.RowPitch, slicePitch = UINT64(f.RowPitch) * ((f.Height + bh - 1) / bh);
      record([=] (D3D12ReplayState& s) {
        s.ctx->copyImageToBuffer(buf, offset, rowPitch, slicePitch, img, layers, so, extent);
      });
    } else if (!dstBuf && !srcBuf) {
      Rc<DxvkImage> di = dr->image(), si = sr->image();
      VkImageSubresourceLayers dl = dr->subresourceLayers(pDst->SubresourceIndex);
      VkImageSubresourceLayers sl = sr->subresourceLayers(pSrc->SubresourceIndex);
      VkOffset3D so = { 0, 0, 0 };
      VkExtent3D extent = si->mipLevelExtent(sl.mipLevel);
      if (box) {
        so = { int32_t(box->left), int32_t(box->top), int32_t(box->front) };
        extent = { box->right - box->left, box->bottom - box->top, box->back - box->front };
      }
      record([=] (D3D12ReplayState& s) {
        s.ctx->copyImage(di, dl, VkOffset3D { int32_t(dx), int32_t(dy), int32_t(dz) }, si, sl, so, extent);
      });
    } else {
      unsupported("CopyTextureRegion between two buffers");
    }
  }

  void STDMETHODCALLTYPE D3D12CommandList::CopyResource(ID3D12Resource* pDst, ID3D12Resource* pSrc) {
    auto* dr = static_cast<D3D12Resource*>(pDst);
    auto* sr = static_cast<D3D12Resource*>(pSrc);
    if (dr->isBuffer()) {
      Rc<DxvkBuffer> d = dr->buffer(), s2 = sr->buffer();
      VkDeviceSize n = std::min(d->info().size, s2->info().size);
      record([=] (D3D12ReplayState& s) { s.ctx->copyBuffer(d, 0, s2, 0, n); });
      return;
    }
    Rc<DxvkImage> di = dr->image(), si = sr->image();
    uint32_t mips = std::min(dr->mipLevels(), sr->mipLevels());
    uint32_t layers = std::min(dr->layers(), sr->layers());
    record([=] (D3D12ReplayState& s) {
      for (uint32_t m = 0; m < mips; m++) {
        VkImageSubresourceLayers l = { imageFormatInfo(di->info().format)->aspectMask, m, 0, layers };
        s.ctx->copyImage(di, l, VkOffset3D { 0, 0, 0 }, si, l, VkOffset3D { 0, 0, 0 }, si->mipLevelExtent(m));
      }
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ResolveSubresource(ID3D12Resource* pDst, UINT dstSub, ID3D12Resource* pSrc, UINT srcSub, DXGI_FORMAT format) {
    auto* dr = static_cast<D3D12Resource*>(pDst);
    auto* sr = static_cast<D3D12Resource*>(pSrc);
    Rc<DxvkImage> di = dr->image(), si = sr->image();
    VkImageResolve region;
    region.srcSubresource = sr->subresourceLayers(srcSub);
    region.dstSubresource = dr->subresourceLayers(dstSub);
    region.srcOffset = { 0, 0, 0 };
    region.dstOffset = { 0, 0, 0 };
    region.extent = si->mipLevelExtent(region.srcSubresource.mipLevel);
    VkFormat vf = m_device->lookupFormat(format, DXGI_VK_FORMAT_MODE_COLOR).Format;
    record([=] (D3D12ReplayState& s) { s.ctx->resolveImage(di, si, region, vf); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY t) {
    record([t] (D3D12ReplayState& s) {
      if (s.topology != t) { s.topology = t; s.iaDirty = true; }
    });
  }

  // D3D12 always scissors. Viewports and scissor rects are set together on
  // the DXVK side, so each call records the current pair.
  void D3D12CommandList::recordViewports() {
    UINT n = m_viewportCount;
    if (!n) return;
    auto v = m_viewports;
    std::array<VkRect2D, 16> sc;
    for (UINT i = 0; i < n; i++)
      sc[i] = i < m_scissorCount ? m_scissors[i] : VkRect2D { { 0, 0 }, { 0, 0 } };
    record([n, v, sc] (D3D12ReplayState& s) { s.ctx->setViewports(n, v.data(), sc.data()); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::RSSetViewports(UINT n, const D3D12_VIEWPORT* vps) {
    n = std::min(n, 16u);
    for (UINT i = 0; i < n; i++)
      m_viewports[i] = VkViewport { vps[i].TopLeftX, vps[i].Height + vps[i].TopLeftY, vps[i].Width, -vps[i].Height, vps[i].MinDepth, vps[i].MaxDepth };
    m_viewportCount = n;
    recordViewports();
  }

  void STDMETHODCALLTYPE D3D12CommandList::RSSetScissorRects(UINT n, const D3D12_RECT* rects) {
    n = std::min(n, 16u);
    for (UINT i = 0; i < n; i++) {
      int32_t x0 = std::max<int32_t>(0, rects[i].left), y0 = std::max<int32_t>(0, rects[i].top);
      int32_t x1 = std::max<int32_t>(x0, rects[i].right), y1 = std::max<int32_t>(y0, rects[i].bottom);
      m_scissors[i] = VkRect2D { { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } };
    }
    m_scissorCount = n;
    recordViewports();
  }

  void STDMETHODCALLTYPE D3D12CommandList::OMSetBlendFactor(const FLOAT f[4]) {
    DxvkBlendConstants c = { f ? f[0] : 1.0f, f ? f[1] : 1.0f, f ? f[2] : 1.0f, f ? f[3] : 1.0f };
    record([c] (D3D12ReplayState& s) { s.ctx->setBlendConstants(c); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::OMSetStencilRef(UINT ref) {
    record([ref] (D3D12ReplayState& s) { s.ctx->setStencilReference(ref); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ExecuteBundle(ID3D12GraphicsCommandList* pList) {
    auto* b = static_cast<D3D12CommandList*>(pList);
    for (const auto& c : b->commands())
      m_cmds.push_back(c);
  }

  void STDMETHODCALLTYPE D3D12CommandList::IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* v) {
    if (!v) return;
    DxvkBufferSlice slice = m_device->sliceVa(v->BufferLocation, v->SizeInBytes);
    VkIndexType type = v->Format == DXGI_FORMAT_R16_UINT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    record([slice, type] (D3D12ReplayState& s) { s.ctx->bindIndexBuffer(slice, type); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::IASetVertexBuffers(UINT start, UINT n, const D3D12_VERTEX_BUFFER_VIEW* views) {
    for (UINT i = 0; i < n && start + i < 32; i++) {
      DxvkBufferSlice slice = views ? m_device->sliceVa(views[i].BufferLocation, views[i].SizeInBytes) : DxvkBufferSlice();
      UINT stride = views ? views[i].StrideInBytes : 0;
      UINT slot = start + i;
      record([slice, stride, slot] (D3D12ReplayState& s) { s.ctx->bindVertexBuffer(slot, slice, stride); });
    }
  }

  void STDMETHODCALLTYPE D3D12CommandList::OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs, BOOL single,
      const D3D12_CPU_DESCRIPTOR_HANDLE* dsv) {
    // RTV and DSV descriptors are read when the command is recorded.
    DxvkRenderTargets rt;
    for (UINT i = 0; i < n && i < 8; i++) {
      const D3D12Descriptor* d = single ? DescFromCpu(rtvs[0]) + i : DescFromCpu(rtvs[i]);
      if (d->image != nullptr) {
        rt.color[i].view = d->image;
        rt.color[i].layout = d->image->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      }
    }
    if (dsv) {
      const D3D12Descriptor* d = DescFromCpu(*dsv);
      if (d->image != nullptr) {
        rt.depth.view = d->image;
        rt.depth.layout = d->image->pickLayout(VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
      }
    }
    record([rt] (D3D12ReplayState& s) { s.ctx->bindRenderTargets(rt); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE h, D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil,
      UINT numRects, const D3D12_RECT* rects) {
    Rc<DxvkImageView> view = DescFromCpu(h)->image;
    if (view == nullptr) return;
    VkImageAspectFlags aspects = 0;
    if (flags & D3D12_CLEAR_FLAG_DEPTH) aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (flags & D3D12_CLEAR_FLAG_STENCIL) aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    aspects &= imageFormatInfo(view->info().format)->aspectMask;
    VkClearValue v;
    v.depthStencil = { depth, stencil };
    record([view, aspects, v] (D3D12ReplayState& s) { s.ctx->clearRenderTarget(view, aspects, v); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE h, const FLOAT color[4], UINT numRects, const D3D12_RECT* rects) {
    Rc<DxvkImageView> view = DescFromCpu(h)->image;
    if (view == nullptr) return;
    VkClearValue v;
    const DxvkFormatInfo* fi = imageFormatInfo(view->info().format);
    for (uint32_t i = 0; i < 4; i++) {
      if (fi->flags.any(DxvkFormatFlag::SampledUInt, DxvkFormatFlag::SampledSInt))
        v.color.uint32[i] = uint32_t(color[i]);
      else
        v.color.float32[i] = color[i];
    }
    if (!numRects) {
      record([view, v] (D3D12ReplayState& s) { s.ctx->clearRenderTarget(view, VK_IMAGE_ASPECT_COLOR_BIT, v); });
      return;
    }
    std::vector<VkRect2D> r;
    for (UINT i = 0; i < numRects; i++) {
      int32_t x0 = std::max<int32_t>(0, rects[i].left), y0 = std::max<int32_t>(0, rects[i].top);
      int32_t x1 = std::max<int32_t>(x0, rects[i].right), y1 = std::max<int32_t>(y0, rects[i].bottom);
      r.push_back({ { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } });
    }
    record([view, v, r] (D3D12ReplayState& s) {
      for (const VkRect2D& rc : r)
        s.ctx->clearImageView(view, VkOffset3D { rc.offset.x, rc.offset.y, 0 },
          VkExtent3D { rc.extent.width, rc.extent.height, 1 }, VK_IMAGE_ASPECT_COLOR_BIT, v);
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE h, ID3D12Resource*, const UINT values[4], UINT, const D3D12_RECT*) {
    const D3D12Descriptor* d = DescFromCpu(h);
    VkClearValue v;
    for (uint32_t i = 0; i < 4; i++) v.color.uint32[i] = values[i];
    Rc<DxvkImageView> img = d->image;
    Rc<DxvkBufferView> bv = d->bufferView;
    record([img, bv, v] (D3D12ReplayState& s) {
      if (img != nullptr)
        s.ctx->clearImageView(img, VkOffset3D { 0, 0, 0 }, img->mipLevelExtent(0), VK_IMAGE_ASPECT_COLOR_BIT, v);
      else if (bv != nullptr)
        s.ctx->clearBufferView(bv, 0, bv->elementCount(), v.color);
    });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE h, ID3D12Resource*, const FLOAT values[4], UINT, const D3D12_RECT*) {
    const D3D12Descriptor* d = DescFromCpu(h);
    VkClearValue v;
    for (uint32_t i = 0; i < 4; i++) v.color.float32[i] = values[i];
    Rc<DxvkImageView> img = d->image;
    Rc<DxvkBufferView> bv = d->bufferView;
    record([img, bv, v] (D3D12ReplayState& s) {
      if (img != nullptr)
        s.ctx->clearImageView(img, VkOffset3D { 0, 0, 0 }, img->mipLevelExtent(0), VK_IMAGE_ASPECT_COLOR_BIT, v);
      else if (bv != nullptr)
        s.ctx->clearBufferView(bv, 0, bv->elementCount(), v.color);
    });
  }


  // ================================================================ stage 79: queries
  void STDMETHODCALLTYPE D3D12CommandList::BeginQuery(ID3D12QueryHeap* pHeap, D3D12_QUERY_TYPE type, UINT i) {
    auto* h = static_cast<D3D12QueryHeap*>(pHeap);
    if (!h || type == D3D12_QUERY_TYPE_TIMESTAMP) return;
    Rc<DxvkGpuQuery> q = h->query(i);
    if (q == nullptr) return;
    Com<D3D12QueryHeap, false> keep = h;
    record([q, keep] (D3D12ReplayState& s) { s.ctx->beginQuery(q); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::EndQuery(ID3D12QueryHeap* pHeap, D3D12_QUERY_TYPE type, UINT i) {
    auto* h = static_cast<D3D12QueryHeap*>(pHeap);
    if (!h) return;
    Rc<DxvkGpuQuery> q = h->query(i);
    if (q == nullptr) return;
    Com<D3D12QueryHeap, false> keep = h;
    bool ts = type == D3D12_QUERY_TYPE_TIMESTAMP;
    record([q, keep, ts, i] (D3D12ReplayState& s) {
      if (ts) s.ctx->writeTimestamp(q); else s.ctx->endQuery(q);
      keep->markUsed(i);
    });
  }

  // The results go into a buffer on the GPU's time line: the work before is done
  // first, then the numbers are read and written in with the commands that follow.
  void STDMETHODCALLTYPE D3D12CommandList::ResolveQueryData(ID3D12QueryHeap* pHeap, D3D12_QUERY_TYPE type, UINT start, UINT n,
      ID3D12Resource* pDst, UINT64 offset) {
    auto* h = static_cast<D3D12QueryHeap*>(pHeap);
    auto* d = static_cast<D3D12Resource*>(pDst);
    if (!h || !d || d->buffer() == nullptr || !n) return;
    Com<D3D12QueryHeap, false> keep = h;
    Rc<DxvkBuffer> dst = d->buffer();
    uint64_t freq = m_device->timestampFrequency();
    record([keep, dst, type, start, n, offset, freq] (D3D12ReplayState& s) {
      bool stats = type == D3D12_QUERY_TYPE_PIPELINE_STATISTICS;
      size_t each = stats ? sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS) : sizeof(UINT64);
      std::vector<uint8_t> out(each * n, 0);
      s.finishAll();
      for (UINT k = 0; k < n; k++) {
        UINT i = start + k;
        Rc<DxvkGpuQuery> q = keep->query(i);
        if (q == nullptr || !keep->used(i)) continue;
        DxvkQueryData data = { };
        DxvkGpuQueryStatus st = q->getData(data);
        for (int tries = 0; st == DxvkGpuQueryStatus::Pending && tries < 1000; tries++) {
          Sleep(1);
          st = q->getData(data);
        }
        if (st != DxvkGpuQueryStatus::Available) continue;
        uint8_t* o = out.data() + each * k;
        if (stats) std::memcpy(o, &data.statistic, std::min(each, sizeof(data.statistic)));
        else {
          UINT64 v = type == D3D12_QUERY_TYPE_TIMESTAMP ? data.timestamp.time
                   : type == D3D12_QUERY_TYPE_BINARY_OCCLUSION ? (data.occlusion.samplesPassed ? 1 : 0)
                   : data.occlusion.samplesPassed;
          std::memcpy(o, &v, sizeof v);
        }
      }
      (void)freq;
      for (size_t at = 0; at < out.size(); at += 65536) {
        size_t len = std::min<size_t>(65536, out.size() - at);
        s.ctx->updateBuffer(dst, offset + at, len, out.data() + at);
      }
    });
  }

  // ================================================================ stage 79: indirect work
  // A signature with one draw or dispatch goes to the GPU as it is. Anything
  // else (per-draw constants, views or buffers, or dispatches with a count) is
  // read back after the work before it is done and played out here.
  void STDMETHODCALLTYPE D3D12CommandList::ExecuteIndirect(ID3D12CommandSignature* pSig, UINT maxCount,
      ID3D12Resource* pArgs, UINT64 argOffset, ID3D12Resource* pCount, UINT64 countOffset) {
    auto* sig = static_cast<D3D12CommandSignature*>(pSig);
    auto* ar = static_cast<D3D12Resource*>(pArgs);
    auto* cr = static_cast<D3D12Resource*>(pCount);
    if (!sig || !ar || ar->buffer() == nullptr || !maxCount) return;
    Com<D3D12CommandSignature, false> keep = sig;
    Rc<DxvkBuffer> args = ar->buffer();
    Rc<DxvkBuffer> count = cr ? cr->buffer() : nullptr;
    bool gpuCount = count != nullptr && m_device->indirectCount();
    bool direct = sig->simple && (count == nullptr || (gpuCount && sig->last != D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH));
    int c = sig->last == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH ? 1 : 0;
    D3D12Device* dev = m_device;
    record([=] (D3D12ReplayState& s) {
      UINT stride = keep->stride;
      if (direct) {
        DxvkBufferSlice a(args), n = count != nullptr ? DxvkBufferSlice(count) : DxvkBufferSlice();
        s.ctx->bindDrawBuffers(a, n);
        switch (keep->last) {
          case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
            if (!s.prepareDraw()) return;
            if (count != nullptr) s.ctx->drawIndirectCount(argOffset, countOffset, maxCount, stride);
            else s.ctx->drawIndirect(argOffset, maxCount, stride);
            break;
          case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
            if (!s.prepareDraw()) return;
            if (count != nullptr) s.ctx->drawIndexedIndirectCount(argOffset, countOffset, maxCount, stride);
            else s.ctx->drawIndexedIndirect(argOffset, maxCount, stride);
            break;
          default:
            if (!s.prepareDispatch()) return;
            for (UINT i = 0; i < maxCount; i++) s.ctx->dispatchIndirect(argOffset + UINT64(i) * stride);
            break;
        }
        return;
      }
      // read the arguments (and the count) back, then do each step here
      UINT n = maxCount;
      if (count != nullptr) {
        const uint8_t* p = s.readBack(DxvkBufferSlice(count, countOffset, 4), 4);
        UINT v;
        std::memcpy(&v, p, 4);
        n = std::min(n, v);
      }
      if (!n) return;
      VkDeviceSize bytes = VkDeviceSize(stride) * (n - 1) + 64;
      bytes = std::min(bytes, args->info().size - argOffset);
      std::vector<uint8_t> copy(bytes);
      std::memcpy(copy.data(), s.readBack(DxvkBufferSlice(args, argOffset, bytes), bytes), bytes);
      D3D12RootSignature* rs = s.root[c];
      for (UINT i = 0; i < n; i++) {
        const uint8_t* p = copy.data() + size_t(i) * stride;
        if (size_t(i) * stride >= copy.size()) break;
        for (const D3D12_INDIRECT_ARGUMENT_DESC& a : keep->args) {
          switch (a.Type) {
            case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT: {
              UINT idx = a.Constant.RootParameterIndex, off = a.Constant.DestOffsetIn32BitValues, cnt = a.Constant.Num32BitValuesToSet;
              if (idx < 64 && off < 64) {
                cnt = std::min(cnt, 64 - off);
                std::memcpy(&s.args[c].consts[idx][off], p, cnt * 4);
                s.args[c].constDirty[idx] = true;
              }
              p += 4 * a.Constant.Num32BitValuesToSet;
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
            case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
            case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: {
              UINT64 va;
              std::memcpy(&va, p, 8);
              p += 8;
              UINT idx = a.ConstantBufferView.RootParameterIndex;
              if (idx >= 64) break;
              bool cbv = a.Type == D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
              DxvkBufferSlice slice = dev->sliceVa(va, cbv ? 65536 : 0);
              s.args[c].view[idx] = slice;
              s.args[c].rootView[idx] = nullptr;
              if (!cbv && slice.defined()) {
                DxvkBufferViewCreateInfo v;
                v.format = VK_FORMAT_R32_UINT;
                v.rangeOffset = slice.offset();
                v.rangeLength = slice.length() & ~VkDeviceSize(3);
                if (v.rangeLength) s.args[c].rootView[idx] = dev->dxvk()->createBufferView(slice.buffer(), v);
              }
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: {
              D3D12_VERTEX_BUFFER_VIEW v;
              std::memcpy(&v, p, sizeof v);
              p += sizeof v;
              s.ctx->bindVertexBuffer(a.VertexBuffer.Slot, dev->sliceVa(v.BufferLocation, v.SizeInBytes), v.StrideInBytes);
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW: {
              D3D12_INDEX_BUFFER_VIEW v;
              std::memcpy(&v, p, sizeof v);
              p += sizeof v;
              s.ctx->bindIndexBuffer(dev->sliceVa(v.BufferLocation, v.SizeInBytes), v.Format == DXGI_FORMAT_R16_UINT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW: {
              D3D12_DRAW_ARGUMENTS d;
              std::memcpy(&d, p, sizeof d);
              p += sizeof d;
              if (d.VertexCountPerInstance && d.InstanceCount && s.prepareDraw())
                s.ctx->draw(d.VertexCountPerInstance, d.InstanceCount, d.StartVertexLocation, d.StartInstanceLocation);
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED: {
              D3D12_DRAW_INDEXED_ARGUMENTS d;
              std::memcpy(&d, p, sizeof d);
              p += sizeof d;
              if (d.IndexCountPerInstance && d.InstanceCount && s.prepareDraw())
                s.ctx->drawIndexed(d.IndexCountPerInstance, d.InstanceCount, d.StartIndexLocation, d.BaseVertexLocation, d.StartInstanceLocation);
            } break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH: {
              D3D12_DISPATCH_ARGUMENTS d;
              std::memcpy(&d, p, sizeof d);
              p += sizeof d;
              if (d.ThreadGroupCountX && d.ThreadGroupCountY && d.ThreadGroupCountZ && s.prepareDispatch())
                s.ctx->dispatch(d.ThreadGroupCountX, d.ThreadGroupCountY, d.ThreadGroupCountZ);
            } break;
            default: break;
          }
        }
      }
      (void)rs;
    });
  }

  // ================================================================ stage 79: ID3D12GraphicsCommandList1 .. 4
  void STDMETHODCALLTYPE D3D12CommandList::OMSetDepthBounds(FLOAT mn, FLOAT mx) {
    DxvkDepthBounds b;
    b.enableDepthBounds = !(mn <= 0.0f && mx >= 1.0f);
    b.minDepthBounds = mn;
    b.maxDepthBounds = mx;
    if (!m_device->dxvk()->features().core.features.depthBounds) return;
    record([b] (D3D12ReplayState& s) { s.ctx->setDepthBounds(b); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::ResolveSubresourceRegion(ID3D12Resource* pDst, UINT dstSub, UINT dx, UINT dy,
      ID3D12Resource* pSrc, UINT srcSub, D3D12_RECT* rect, DXGI_FORMAT format, D3D12_RESOLVE_MODE mode) {
    auto* dr = static_cast<D3D12Resource*>(pDst);
    auto* sr = static_cast<D3D12Resource*>(pSrc);
    if (!dr || !sr || dr->image() == nullptr || sr->image() == nullptr) return;
    if (mode != D3D12_RESOLVE_MODE_AVERAGE && mode != D3D12_RESOLVE_MODE_DECOMPRESS) { unsupported("resolve modes other than average"); return; }
    Rc<DxvkImage> di = dr->image(), si = sr->image();
    VkImageResolve region;
    region.srcSubresource = sr->subresourceLayers(srcSub);
    region.dstSubresource = dr->subresourceLayers(dstSub);
    VkExtent3D ext = si->mipLevelExtent(region.srcSubresource.mipLevel);
    region.srcOffset = { 0, 0, 0 };
    if (rect) {
      region.srcOffset = { int32_t(rect->left), int32_t(rect->top), 0 };
      ext = { uint32_t(rect->right - rect->left), uint32_t(rect->bottom - rect->top), 1 };
    }
    region.dstOffset = { int32_t(dx), int32_t(dy), 0 };
    region.extent = ext;
    VkFormat vf = m_device->lookupFormat(format, DXGI_VK_FORMAT_MODE_COLOR).Format;
    record([=] (D3D12ReplayState& s) { s.ctx->resolveImage(di, si, region, vf); });
  }

  void STDMETHODCALLTYPE D3D12CommandList::WriteBufferImmediate(UINT n, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* params,
      const D3D12_WRITEBUFFERIMMEDIATE_MODE*) {
    // the modes only say when the GPU writes: here every write is in command order
    for (UINT i = 0; i < n; i++) {
      DxvkBufferSlice slice = m_device->sliceVa(params[i].Dest, 4);
      if (!slice.defined()) continue;
      Rc<DxvkBuffer> b = slice.buffer();
      VkDeviceSize off = slice.offset();
      UINT32 v = params[i].Value;
      record([b, off, v] (D3D12ReplayState& s) { s.ctx->updateBuffer(b, off, 4, &v); });
    }
  }

  // A render pass: the targets are bound, cleared where it begins with a clear,
  // and resolved where it ends with one.
  void STDMETHODCALLTYPE D3D12CommandList::BeginRenderPass(UINT n, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* rts,
      const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* ds, D3D12_RENDER_PASS_FLAGS) {
    n = std::min(n, 8u);
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> handles;
    for (UINT i = 0; i < n; i++) handles[i] = rts[i].cpuDescriptor;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = ds ? ds->cpuDescriptor : D3D12_CPU_DESCRIPTOR_HANDLE { 0 };
    OMSetRenderTargets(n, n ? handles.data() : nullptr, FALSE, ds && dsv.ptr ? &dsv : nullptr);
    m_rpResolves.clear();
    for (UINT i = 0; i < n; i++) {
      if (rts[i].BeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR)
        ClearRenderTargetView(rts[i].cpuDescriptor, rts[i].BeginningAccess.Clear.ClearValue.Color, 0, nullptr);
      const auto& e = rts[i].EndingAccess;
      if (e.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE && e.Resolve.pSrcResource && e.Resolve.pDstResource) {
        for (UINT k = 0; k < e.Resolve.SubresourceCount; k++) {
          PendingResolve r;
          r.src = static_cast<D3D12Resource*>(e.Resolve.pSrcResource);
          r.dst = static_cast<D3D12Resource*>(e.Resolve.pDstResource);
          r.srcSub = e.Resolve.pSubresourceParameters[k].SrcSubresource;
          r.dstSub = e.Resolve.pSubresourceParameters[k].DstSubresource;
          r.format = e.Resolve.Format;
          m_rpResolves.push_back(r);
        }
      }
    }
    if (ds && dsv.ptr) {
      D3D12_CLEAR_FLAGS f = D3D12_CLEAR_FLAGS(0);
      FLOAT depth = 0; UINT8 stencil = 0;
      if (ds->DepthBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
        f = D3D12_CLEAR_FLAGS(f | D3D12_CLEAR_FLAG_DEPTH);
        depth = ds->DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth;
      }
      if (ds->StencilBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
        f = D3D12_CLEAR_FLAGS(f | D3D12_CLEAR_FLAG_STENCIL);
        stencil = ds->StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil;
      }
      if (f) ClearDepthStencilView(dsv, f, depth, stencil, 0, nullptr);
    }
  }

  void STDMETHODCALLTYPE D3D12CommandList::EndRenderPass() {
    for (const PendingResolve& r : m_rpResolves)
      ResolveSubresource(r.dst.ptr(), r.dstSub, r.src.ptr(), r.srcSub, r.format);
    m_rpResolves.clear();
  }

  // ================================================================ queues
  D3D12CommandQueue::D3D12CommandQueue(D3D12Device* device, const D3D12_COMMAND_QUEUE_DESC& desc)
  : D3D12Child(device), m_desc(desc), m_state(new D3D12ReplayState()), m_factory(this) {
    m_context = device->dxvk()->createContext();
    m_context->beginRecording(device->dxvk()->createCommandList());
    m_state->device = device;
    m_state->ctx = m_context.ptr();
  }

  D3D12CommandQueue::~D3D12CommandQueue() {
    flush();
    m_device->dxvk()->waitForIdle();
    delete m_state;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandQueue::QueryInterface(REFIID riid, void** ppv) {
    if (ppv && riid == __uuidof(IWineDXGISwapChainFactory)) {
      *ppv = ref(&m_factory);
      return S_OK;
    }
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12CommandQueue) });
  }

  void D3D12CommandQueue::flush() {
    m_device->flushInit();
    m_context->flushCommandList();
  }

  void STDMETHODCALLTYPE D3D12CommandQueue::ExecuteCommandLists(UINT n, ID3D12CommandList* const* lists) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_device->flushInit();
    for (UINT i = 0; i < n; i++) {
      auto* l = static_cast<D3D12CommandList*>(static_cast<ID3D12GraphicsCommandList*>(lists[i]));
      m_state->reset();
      for (const auto& cmd : l->commands())
        cmd(*m_state);
    }
    m_context->flushCommandList();
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandQueue::Signal(ID3D12Fence* pFence, UINT64 value) {
    if (!pFence) return E_INVALIDARG;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_context->signal(static_cast<D3D12Fence*>(pFence)->signal(), value);
    flush();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandQueue::Wait(ID3D12Fence* pFence, UINT64 value) {
    if (!pFence) return E_INVALIDARG;
    // All queues share one Vulkan queue in submission order, so waiting on the CPU
    // here keeps the order the application asked for.
    static_cast<D3D12Fence*>(pFence)->signal()->wait(value);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandQueue::GetTimestampFrequency(UINT64* f) {
    if (!f) return E_INVALIDARG;
    *f = m_device->timestampFrequency();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandQueue::GetClockCalibration(UINT64* gpu, UINT64* cpu) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    if (cpu) *cpu = c.QuadPart;
    if (gpu) *gpu = c.QuadPart;
    return S_OK;
  }

  // ================================================================ swap chains
  ULONG STDMETHODCALLTYPE D3D12SwapChainFactory::AddRef() { return m_queue->AddRef(); }
  ULONG STDMETHODCALLTYPE D3D12SwapChainFactory::Release() { return m_queue->Release(); }
  HRESULT STDMETHODCALLTYPE D3D12SwapChainFactory::QueryInterface(REFIID riid, void** ppv) { return m_queue->QueryInterface(riid, ppv); }

  HRESULT STDMETHODCALLTYPE D3D12SwapChainFactory::CreateSwapChainForHwnd(IDXGIFactory* pFactory, HWND hWnd,
      const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
      IDXGIOutput*, IDXGISwapChain1** ppSwapChain) {
    if (!ppSwapChain || !pDesc || !hWnd)
      return DXGI_ERROR_INVALID_CALL;
    *ppSwapChain = nullptr;
    DXGI_SWAP_CHAIN_DESC1 desc = *pDesc;
    GetWindowClientSize(hWnd, desc.Width ? nullptr : &desc.Width, desc.Height ? nullptr : &desc.Height);
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs;
    if (pFullscreenDesc) fs = *pFullscreenDesc;
    else {
      fs.RefreshRate = { 0, 0 };
      fs.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
      fs.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
      fs.Windowed = TRUE;
    }
    try {
      Com<D3D12SwapChain> presenter = new D3D12SwapChain(m_queue->device(), m_queue, hWnd, &desc);
      *ppSwapChain = ref(new DxgiSwapChain(pFactory, presenter.ptr(), hWnd, &desc, &fs));
      return S_OK;
    } catch (const DxvkError& e) {
      Logger::err(e.message());
      return E_INVALIDARG;
    }
  }

}
