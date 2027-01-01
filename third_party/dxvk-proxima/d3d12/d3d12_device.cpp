// Proxima's Direct3D 12: device, resources, views, root signatures, pipelines, fences.
// Written for Proxima on DXVK's back end (zlib licence).
#include "d3d12_objects.h"
#include "d3d12_dxil.h"

#include "../dxbc/dxbc_reader.h"
#include "../dxbc/dxbc_util.h"
#include "../dxvk/dxvk_format.h"
#include "../util/sha1/sha1_util.h"

#include <atomic>
#include <climits>
#include <cmath>
#include <memory>
#include <cstring>

namespace dxvk {

  // ================================================================ enum maps
  VkCompareOp D3D12CompareOp(D3D12_COMPARISON_FUNC f) {
    switch (f) {
      case D3D12_COMPARISON_FUNC_NEVER:         return VK_COMPARE_OP_NEVER;
      case D3D12_COMPARISON_FUNC_LESS:          return VK_COMPARE_OP_LESS;
      case D3D12_COMPARISON_FUNC_EQUAL:         return VK_COMPARE_OP_EQUAL;
      case D3D12_COMPARISON_FUNC_LESS_EQUAL:    return VK_COMPARE_OP_LESS_OR_EQUAL;
      case D3D12_COMPARISON_FUNC_GREATER:       return VK_COMPARE_OP_GREATER;
      case D3D12_COMPARISON_FUNC_NOT_EQUAL:     return VK_COMPARE_OP_NOT_EQUAL;
      case D3D12_COMPARISON_FUNC_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
      default:                                  return VK_COMPARE_OP_ALWAYS;
    }
  }

  VkSamplerAddressMode D3D12AddressMode(D3D12_TEXTURE_ADDRESS_MODE m) {
    switch (m) {
      case D3D12_TEXTURE_ADDRESS_MODE_MIRROR:      return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
      case D3D12_TEXTURE_ADDRESS_MODE_CLAMP:       return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      case D3D12_TEXTURE_ADDRESS_MODE_BORDER:      return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
      case D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
      default:                                     return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
  }

  VkBlendFactor D3D12BlendFactor(D3D12_BLEND b, bool alpha) {
    switch (b) {
      case D3D12_BLEND_ZERO:             return VK_BLEND_FACTOR_ZERO;
      case D3D12_BLEND_ONE:              return VK_BLEND_FACTOR_ONE;
      case D3D12_BLEND_SRC_COLOR:        return VK_BLEND_FACTOR_SRC_COLOR;
      case D3D12_BLEND_INV_SRC_COLOR:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
      case D3D12_BLEND_SRC_ALPHA:        return VK_BLEND_FACTOR_SRC_ALPHA;
      case D3D12_BLEND_INV_SRC_ALPHA:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      case D3D12_BLEND_DEST_ALPHA:       return VK_BLEND_FACTOR_DST_ALPHA;
      case D3D12_BLEND_INV_DEST_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
      case D3D12_BLEND_DEST_COLOR:       return VK_BLEND_FACTOR_DST_COLOR;
      case D3D12_BLEND_INV_DEST_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
      case D3D12_BLEND_SRC_ALPHA_SAT:    return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
      case D3D12_BLEND_BLEND_FACTOR:     return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
      case D3D12_BLEND_INV_BLEND_FACTOR: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
      case D3D12_BLEND_SRC1_COLOR:       return VK_BLEND_FACTOR_SRC1_COLOR;
      case D3D12_BLEND_INV_SRC1_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
      case D3D12_BLEND_SRC1_ALPHA:       return VK_BLEND_FACTOR_SRC1_ALPHA;
      case D3D12_BLEND_INV_SRC1_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
      default:                           return VK_BLEND_FACTOR_ZERO;
    }
  }

  VkBlendOp D3D12BlendOp(D3D12_BLEND_OP o) {
    switch (o) {
      case D3D12_BLEND_OP_SUBTRACT:     return VK_BLEND_OP_SUBTRACT;
      case D3D12_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
      case D3D12_BLEND_OP_MIN:          return VK_BLEND_OP_MIN;
      case D3D12_BLEND_OP_MAX:          return VK_BLEND_OP_MAX;
      default:                          return VK_BLEND_OP_ADD;
    }
  }

  VkStencilOp D3D12StencilOp(D3D12_STENCIL_OP o) {
    switch (o) {
      case D3D12_STENCIL_OP_ZERO:     return VK_STENCIL_OP_ZERO;
      case D3D12_STENCIL_OP_REPLACE:  return VK_STENCIL_OP_REPLACE;
      case D3D12_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
      case D3D12_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
      case D3D12_STENCIL_OP_INVERT:   return VK_STENCIL_OP_INVERT;
      case D3D12_STENCIL_OP_INCR:     return VK_STENCIL_OP_INCREMENT_AND_WRAP;
      case D3D12_STENCIL_OP_DECR:     return VK_STENCIL_OP_DECREMENT_AND_WRAP;
      default:                        return VK_STENCIL_OP_KEEP;
    }
  }

  VkLogicOp D3D12LogicOp(D3D12_LOGIC_OP o) {
    static const VkLogicOp map[] = {
      VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_SET, VK_LOGIC_OP_COPY, VK_LOGIC_OP_COPY_INVERTED,
      VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_AND, VK_LOGIC_OP_NAND,
      VK_LOGIC_OP_OR, VK_LOGIC_OP_NOR, VK_LOGIC_OP_XOR, VK_LOGIC_OP_EQUIVALENT,
      VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_OR_INVERTED,
    };
    return uint32_t(o) < 16 ? map[o] : VK_LOGIC_OP_NO_OP;
  }

  VkPrimitiveTopology D3D12Topology(D3D12_PRIMITIVE_TOPOLOGY t, uint32_t* patchPoints) {
    *patchPoints = 0;
    switch (t) {
      case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:         return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
      case D3D_PRIMITIVE_TOPOLOGY_LINELIST:          return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:         return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
      case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:     return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
      case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:     return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
      case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
      case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
      default:
        if (t >= D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST && t <= D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST) {
          *patchPoints = uint32_t(t) - uint32_t(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) + 1;
          return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        }
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
  }

  // ================================================================ blobs
  class D3D12Blob : public ComObject<ID3DBlob> {
  public:
    D3D12Blob(const void* data, size_t size) : m_data((const uint8_t*)data, (const uint8_t*)data + size) { }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) {
      if (!ppv) return E_POINTER;
      *ppv = nullptr;
      static const GUID iidBlob = { 0x8ba5fb08, 0x5195, 0x40e2, { 0xac, 0x58, 0x0d, 0x98, 0x9c, 0x3a, 0x01, 0x02 } };
      if (riid == __uuidof(IUnknown) || riid == iidBlob) { *ppv = ref(this); return S_OK; }
      return E_NOINTERFACE;
    }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() { return m_data.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() { return m_data.size(); }
  private:
    std::vector<uint8_t> m_data;
  };

  HRESULT D3D12CreateBlob(const void* data, size_t size, ID3DBlob** ppBlob) {
    if (!ppBlob) return E_POINTER;
    *ppBlob = ref(new D3D12Blob(data, size));
    return S_OK;
  }

  // ================================================================ root signature blobs
  // Root signatures travel as a DXBC container holding one "RTS0" part, the same
  // binary layout as the D3D12 structures (version 1 = 1.0, version 2 = 1.1).
  static const uint32_t FourCC_DXBC = 0x43425844;   // 'DXBC'
  static const uint32_t FourCC_RTS0 = 0x30535452;   // 'RTS0'

  HRESULT D3D12WriteRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& vdesc, ID3DBlob** ppBlob) {
    bool v11 = vdesc.Version == D3D_ROOT_SIGNATURE_VERSION_1_1;
    std::vector<uint32_t> d;
    auto put = [&] (uint32_t v) { d.push_back(v); };
    uint32_t numParams = v11 ? vdesc.Desc_1_1.NumParameters : vdesc.Desc_1_0.NumParameters;
    uint32_t numSamplers = v11 ? vdesc.Desc_1_1.NumStaticSamplers : vdesc.Desc_1_0.NumStaticSamplers;
    const D3D12_STATIC_SAMPLER_DESC* samplers = v11 ? vdesc.Desc_1_1.pStaticSamplers : vdesc.Desc_1_0.pStaticSamplers;
    put(v11 ? 2 : 1); put(numParams); put(24); put(numSamplers); put(0);
    put(v11 ? vdesc.Desc_1_1.Flags : vdesc.Desc_1_0.Flags);
    size_t paramBase = d.size();
    for (uint32_t i = 0; i < numParams; i++) { put(0); put(0); put(0); }
    for (uint32_t i = 0; i < numParams; i++) {
      size_t slot = paramBase + i * 3;
      if (v11) {
        const D3D12_ROOT_PARAMETER1& p = vdesc.Desc_1_1.pParameters[i];
        d[slot] = p.ParameterType; d[slot + 1] = p.ShaderVisibility; d[slot + 2] = uint32_t(d.size() * 4);
        if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
          put(p.DescriptorTable.NumDescriptorRanges); put(uint32_t((d.size() + 1) * 4));
          for (uint32_t r = 0; r < p.DescriptorTable.NumDescriptorRanges; r++) {
            const D3D12_DESCRIPTOR_RANGE1& rg = p.DescriptorTable.pDescriptorRanges[r];
            put(rg.RangeType); put(rg.NumDescriptors); put(rg.BaseShaderRegister); put(rg.RegisterSpace);
            put(rg.Flags); put(rg.OffsetInDescriptorsFromTableStart);
          }
        } else if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
          put(p.Constants.ShaderRegister); put(p.Constants.RegisterSpace); put(p.Constants.Num32BitValues);
        } else {
          put(p.Descriptor.ShaderRegister); put(p.Descriptor.RegisterSpace); put(p.Descriptor.Flags);
        }
      } else {
        const D3D12_ROOT_PARAMETER& p = vdesc.Desc_1_0.pParameters[i];
        d[slot] = p.ParameterType; d[slot + 1] = p.ShaderVisibility; d[slot + 2] = uint32_t(d.size() * 4);
        if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
          put(p.DescriptorTable.NumDescriptorRanges); put(uint32_t((d.size() + 1) * 4));
          for (uint32_t r = 0; r < p.DescriptorTable.NumDescriptorRanges; r++) {
            const D3D12_DESCRIPTOR_RANGE& rg = p.DescriptorTable.pDescriptorRanges[r];
            put(rg.RangeType); put(rg.NumDescriptors); put(rg.BaseShaderRegister); put(rg.RegisterSpace);
            put(rg.OffsetInDescriptorsFromTableStart);
          }
        } else if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
          put(p.Constants.ShaderRegister); put(p.Constants.RegisterSpace); put(p.Constants.Num32BitValues);
        } else {
          put(p.Descriptor.ShaderRegister); put(p.Descriptor.RegisterSpace);
        }
      }
    }
    d[4] = uint32_t(d.size() * 4);
    for (uint32_t i = 0; i < numSamplers; i++) {
      uint32_t w[13];
      static_assert(sizeof(D3D12_STATIC_SAMPLER_DESC) == sizeof(w), "static sampler size");
      std::memcpy(w, &samplers[i], sizeof(w));
      for (uint32_t k = 0; k < 13; k++) put(w[k]);
    }

    // Wrap in a container: header (32 bytes), one part offset (4), part header (8), data
    uint32_t partSize = uint32_t(d.size() * 4);
    uint32_t total = 32 + 4 + 8 + partSize;
    std::vector<uint32_t> out = { FourCC_DXBC, 0, 0, 0, 0, 1, total, 1, 36, FourCC_RTS0, partSize };
    out.insert(out.end(), d.begin(), d.end());
    return D3D12CreateBlob(out.data(), out.size() * 4, ppBlob);
  }

  HRESULT D3D12ParseRootSignature(const void* blob, SIZE_T size, D3D12_VERSIONED_ROOT_SIGNATURE_DESC* out,
      std::vector<uint8_t>& storage) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(blob);
    auto rd = [&] (const uint8_t* base, size_t lim, size_t off) -> uint32_t {
      if (off + 4 > lim) throw DxvkError("root signature out of range");
      uint32_t v; std::memcpy(&v, base + off, 4); return v;
    };
    try {
      if (size < 32 || rd(b, size, 0) != FourCC_DXBC)
        return E_INVALIDARG;
      uint32_t parts = rd(b, size, 28);
      const uint8_t* rts = nullptr;
      size_t rtsSize = 0;
      for (uint32_t i = 0; i < parts; i++) {
        uint32_t off = rd(b, size, 32 + 4 * i);
        if (rd(b, size, off) == FourCC_RTS0) {
          rtsSize = rd(b, size, off + 4);
          if (off + 8 + rtsSize > size) return E_INVALIDARG;
          rts = b + off + 8;
        }
      }
      if (!rts)
        return E_INVALIDARG;

      uint32_t version = rd(rts, rtsSize, 0);
      uint32_t numParams = rd(rts, rtsSize, 4), paramOff = rd(rts, rtsSize, 8);
      uint32_t numSamplers = rd(rts, rtsSize, 12), samplerOff = rd(rts, rtsSize, 16);
      uint32_t flags = rd(rts, rtsSize, 20);

      // Everything is turned into a 1.1 description kept in 'storage'.
      size_t rangeTotal = 0;
      for (uint32_t i = 0; i < numParams; i++) {
        if (rd(rts, rtsSize, paramOff + 12 * i) == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
          rangeTotal += rd(rts, rtsSize, rd(rts, rtsSize, paramOff + 12 * i + 8));
      }
      storage.assign(numParams * sizeof(D3D12_ROOT_PARAMETER1) + rangeTotal * sizeof(D3D12_DESCRIPTOR_RANGE1)
        + numSamplers * sizeof(D3D12_STATIC_SAMPLER_DESC) + 16, 0);
      auto* params = reinterpret_cast<D3D12_ROOT_PARAMETER1*>(storage.data());
      auto* ranges = reinterpret_cast<D3D12_DESCRIPTOR_RANGE1*>(params + numParams);
      auto* samplers = reinterpret_cast<D3D12_STATIC_SAMPLER_DESC*>(ranges + rangeTotal);

      for (uint32_t i = 0; i < numParams; i++) {
        size_t po = paramOff + 12 * i;
        D3D12_ROOT_PARAMETER1& p = params[i];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE(rd(rts, rtsSize, po));
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY(rd(rts, rtsSize, po + 4));
        uint32_t pay = rd(rts, rtsSize, po + 8);
        if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
          uint32_t n = rd(rts, rtsSize, pay), ro = rd(rts, rtsSize, pay + 4);
          uint32_t stride = version >= 2 ? 24 : 20;
          p.DescriptorTable.NumDescriptorRanges = n;
          p.DescriptorTable.pDescriptorRanges = ranges;
          for (uint32_t r = 0; r < n; r++) {
            size_t o = ro + stride * r;
            ranges->RangeType = D3D12_DESCRIPTOR_RANGE_TYPE(rd(rts, rtsSize, o));
            ranges->NumDescriptors = rd(rts, rtsSize, o + 4);
            ranges->BaseShaderRegister = rd(rts, rtsSize, o + 8);
            ranges->RegisterSpace = rd(rts, rtsSize, o + 12);
            if (version >= 2) {
              ranges->Flags = D3D12_DESCRIPTOR_RANGE_FLAGS(rd(rts, rtsSize, o + 16));
              ranges->OffsetInDescriptorsFromTableStart = rd(rts, rtsSize, o + 20);
            } else {
              ranges->Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
              ranges->OffsetInDescriptorsFromTableStart = rd(rts, rtsSize, o + 16);
            }
            ranges++;
          }
        } else if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
          p.Constants.ShaderRegister = rd(rts, rtsSize, pay);
          p.Constants.RegisterSpace = rd(rts, rtsSize, pay + 4);
          p.Constants.Num32BitValues = rd(rts, rtsSize, pay + 8);
        } else {
          p.Descriptor.ShaderRegister = rd(rts, rtsSize, pay);
          p.Descriptor.RegisterSpace = rd(rts, rtsSize, pay + 4);
          p.Descriptor.Flags = version >= 2 ? D3D12_ROOT_DESCRIPTOR_FLAGS(rd(rts, rtsSize, pay + 8)) : D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
        }
      }
      if (numSamplers) {
        if (samplerOff + numSamplers * sizeof(D3D12_STATIC_SAMPLER_DESC) > rtsSize)
          return E_INVALIDARG;
        std::memcpy(samplers, rts + samplerOff, numSamplers * sizeof(D3D12_STATIC_SAMPLER_DESC));
      }
      out->Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
      out->Desc_1_1.NumParameters = numParams;
      out->Desc_1_1.pParameters = params;
      out->Desc_1_1.NumStaticSamplers = numSamplers;
      out->Desc_1_1.pStaticSamplers = samplers;
      out->Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAGS(flags);
      return S_OK;
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: bad root signature: ", e.message()));
      return E_INVALIDARG;
    }
  }

  D3D12RootSignature::D3D12RootSignature(D3D12Device* device, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& vd)
  : D3D12Child(device) {
    // The description here is always 1.1 (the parser converts).
    const D3D12_ROOT_SIGNATURE_DESC1& d = vd.Desc_1_1;
    for (uint32_t i = 0; i < d.NumParameters; i++) {
      const D3D12_ROOT_PARAMETER1& p = d.pParameters[i];
      D3D12RootParam rp;
      rp.type = p.ParameterType;
      rp.visibility = p.ShaderVisibility;
      if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        UINT running = 0;
        for (uint32_t r = 0; r < p.DescriptorTable.NumDescriptorRanges; r++) {
          const D3D12_DESCRIPTOR_RANGE1& rg = p.DescriptorTable.pDescriptorRanges[r];
          D3D12RootRange rr;
          rr.type = rg.RangeType;
          rr.count = rg.NumDescriptors;
          rr.baseRegister = rg.BaseShaderRegister;
          rr.space = rg.RegisterSpace;
          rr.offset = rg.OffsetInDescriptorsFromTableStart == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND
            ? running : rg.OffsetInDescriptorsFromTableStart;
          running = rr.offset + (rr.count == UINT_MAX ? 0 : rr.count);
          if (rr.space != 0)
            Logger::warn(str::format("D3D12: register space ", rr.space, " not supported yet"));
          rp.ranges.push_back(rr);
        }
      } else if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
        rp.reg = p.Constants.ShaderRegister;
        rp.space = p.Constants.RegisterSpace;
        rp.num32 = p.Constants.Num32BitValues;
      } else {
        rp.reg = p.Descriptor.ShaderRegister;
        rp.space = p.Descriptor.RegisterSpace;
      }
      params.push_back(std::move(rp));
    }
    for (uint32_t i = 0; i < d.NumStaticSamplers; i++) {
      const D3D12_STATIC_SAMPLER_DESC& s = d.pStaticSamplers[i];
      D3D12_SAMPLER_DESC sd = { };
      sd.Filter = s.Filter;
      sd.AddressU = s.AddressU; sd.AddressV = s.AddressV; sd.AddressW = s.AddressW;
      sd.MipLODBias = s.MipLODBias; sd.MaxAnisotropy = s.MaxAnisotropy;
      sd.ComparisonFunc = s.ComparisonFunc;
      float border = s.BorderColor == D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE ? 1.0f : 0.0f;
      float borderA = s.BorderColor == D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK ? 0.0f : 1.0f;
      sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = border;
      sd.BorderColor[3] = borderA;
      sd.MinLOD = s.MinLOD; sd.MaxLOD = s.MaxLOD;
      samplers.push_back({ s.ShaderRegister, s.RegisterSpace, s.ShaderVisibility, device->createSampler(sd) });
    }
  }

  HRESULT STDMETHODCALLTYPE D3D12RootSignature::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12RootSignature) });
  }

  // ================================================================ descriptor heaps
  D3D12DescriptorHeap::D3D12DescriptorHeap(D3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC& desc)
  : D3D12Child(device), m_desc(desc), m_descs(std::max(desc.NumDescriptors, 1u)) { }

  HRESULT STDMETHODCALLTYPE D3D12DescriptorHeap::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12DescriptorHeap) });
  }

  // ================================================================ resources
  static VkImageLayout PickImageLayout(D3D12_RESOURCE_FLAGS f) {
    if (f & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
      return VK_IMAGE_LAYOUT_GENERAL;
    if ((f & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) && (f & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
      return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (f & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (f & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      return VK_IMAGE_LAYOUT_GENERAL;
    return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }

  D3D12Resource::D3D12Resource(D3D12Device* device, const D3D12_HEAP_PROPERTIES& heap,
      D3D12_HEAP_FLAGS heapFlags, const D3D12_RESOURCE_DESC& desc)
  : D3D12Child(device), m_heap(heap), m_heapFlags(heapFlags), m_desc(desc) {
    if (m_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
      DxvkBufferCreateInfo info;
      info.size   = align(std::max<UINT64>(m_desc.Width, 16), 256);
      info.usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                  | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                  | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT
                  | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                  | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                  | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                  | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
      info.access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT
                  | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                  | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT
                  | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
      VkMemoryPropertyFlags mem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
      D3D12_HEAP_TYPE type = heap.Type;
      if (type == D3D12_HEAP_TYPE_CUSTOM)
        type = heap.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_BACK ? D3D12_HEAP_TYPE_READBACK
             : heap.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE ? D3D12_HEAP_TYPE_UPLOAD
             : D3D12_HEAP_TYPE_DEFAULT;
      if (type == D3D12_HEAP_TYPE_UPLOAD)
        mem = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      else if (type == D3D12_HEAP_TYPE_READBACK)
        mem = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
      m_buffer = device->dxvk()->createBuffer(info, mem);
      m_va = device->allocVa(info.size, this);
      return;
    }

    bool depth = m_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    DXGI_VK_FORMAT_INFO fmt = device->lookupFormat(m_desc.Format, depth ? DXGI_VK_FORMAT_MODE_DEPTH : DXGI_VK_FORMAT_MODE_ANY);
    m_format = fmt.Format;
    if (m_format == VK_FORMAT_UNDEFINED)
      throw DxvkError(str::format("D3D12: unsupported texture format ", m_desc.Format));

    if (!m_desc.MipLevels) {
      UINT64 maxDim = std::max<UINT64>(m_desc.Width, m_desc.Height);
      if (m_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
        maxDim = std::max<UINT64>(maxDim, m_desc.DepthOrArraySize);
      UINT16 levels = 1;
      while (maxDim > 1) { maxDim >>= 1; levels++; }
      m_desc.MipLevels = levels;
    }

    DxvkImageCreateInfo info;
    info.type = m_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D ? VK_IMAGE_TYPE_1D
              : m_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = m_format;
    info.flags = depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.sampleCount = VkSampleCountFlagBits(std::max(m_desc.SampleDesc.Count, 1u));
    info.extent = { uint32_t(m_desc.Width), std::max(uint32_t(m_desc.Height), 1u),
                    info.type == VK_IMAGE_TYPE_3D ? uint32_t(m_desc.DepthOrArraySize) : 1u };
    info.numLayers = info.type == VK_IMAGE_TYPE_3D ? 1u : std::max<uint32_t>(m_desc.DepthOrArraySize, 1);
    info.mipLevels = m_desc.MipLevels;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    if (!(m_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
      info.usage  |= VK_IMAGE_USAGE_SAMPLED_BIT;
      info.stages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      info.access |= VK_ACCESS_SHADER_READ_BIT;
    }
    if (m_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) {
      info.usage  |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      info.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      info.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if (depth) {
      info.usage  |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
      info.stages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      info.access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    if (m_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
      info.usage  |= VK_IMAGE_USAGE_STORAGE_BIT;
      info.stages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      info.access |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    }
    if (info.type == VK_IMAGE_TYPE_2D && info.numLayers % 6 == 0 && info.extent.width == info.extent.height
     && info.sampleCount == VK_SAMPLE_COUNT_1_BIT)
      info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (info.type == VK_IMAGE_TYPE_3D && (m_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))
      info.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.layout = PickImageLayout(m_desc.Flags);
    m_image = device->dxvk()->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    device->initImage(m_image);
  }

  D3D12Resource::D3D12Resource(D3D12Device* device, const D3D12_RESOURCE_DESC& desc, Rc<DxvkImage> image)
  : D3D12Child(device), m_desc(desc), m_image(std::move(image)) {
    m_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    m_format = m_image->info().format;
  }

  D3D12Resource::~D3D12Resource() {
    if (m_va)
      m_device->freeVa(m_va);
  }

  HRESULT STDMETHODCALLTYPE D3D12Resource::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12Resource) });
  }

  HRESULT STDMETHODCALLTYPE D3D12Resource::Map(UINT Subresource, const D3D12_RANGE*, void** ppData) {
    if (m_buffer == nullptr || !m_buffer->mapPtr(0))
      return E_INVALIDARG;
    if (ppData)
      *ppData = m_buffer->mapPtr(0);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12Resource::GetHeapProperties(D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS* pHeapFlags) {
    if (pHeapProperties) *pHeapProperties = m_heap;
    if (pHeapFlags) *pHeapFlags = m_heapFlags;
    return S_OK;
  }

  VkImageSubresourceLayers D3D12Resource::subresourceLayers(UINT sub) const {
    VkImageSubresourceLayers l;
    const DxvkFormatInfo* fi = imageFormatInfo(m_format);
    uint32_t mips = m_desc.MipLevels, lays = layers();
    uint32_t plane = sub / (mips * lays);
    l.aspectMask = fi->aspectMask;
    if ((fi->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) && (fi->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT))
      l.aspectMask = plane ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    l.mipLevel = sub % mips;
    l.baseArrayLayer = (sub / mips) % lays;
    l.layerCount = 1;
    return l;
  }

  // ================================================================ fences
  D3D12Fence::D3D12Fence(D3D12Device* device, UINT64 value)
  : D3D12Child(device), m_fence(new sync::CallbackFence(value)) { }

  HRESULT STDMETHODCALLTYPE D3D12Fence::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12Fence) });
  }

  HRESULT STDMETHODCALLTYPE D3D12Fence::SetEventOnCompletion(UINT64 Value, HANDLE hEvent) {
    if (!hEvent) {
      m_fence->wait(Value);
      return S_OK;
    }
    m_fence->setCallback(Value, [hEvent] () { SetEvent(hEvent); });
    return S_OK;
  }

  // ================================================================ allocators
  HRESULT STDMETHODCALLTYPE D3D12CommandAllocator::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12CommandAllocator) });
  }

  // ================================================================ pipelines
  HRESULT STDMETHODCALLTYPE D3D12PipelineState::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12PipelineState) });
  }

  HRESULT D3D12PipelineState::compileShader(const D3D12_SHADER_BYTECODE& code, Rc<DxvkShader>& out, const char* what,
      const D3D12DxilLink* link) {
    if (!code.pShaderBytecode || !code.BytecodeLength)
      return S_OK;
    if (D3D12IsDxil(code.pShaderBytecode, code.BytecodeLength)) {
      D3D12DxilLink l = link ? *link : D3D12DxilLink();
      l.demoteToHelper = m_device->dxvk()->features().extShaderDemoteToHelperInvocation.shaderDemoteToHelperInvocation;
      out = D3D12CompileDxil(code.pShaderBytecode, code.BytecodeLength, l);
      return out != nullptr ? S_OK : E_INVALIDARG;
    }
    try {
      DxbcReader reader(reinterpret_cast<const char*>(code.pShaderBytecode), code.BytecodeLength);
      DxbcModule module(reader);
      DxbcModuleInfo info;
      info.options = m_device->dxbcOptions();
      info.tess = nullptr;
      info.xfb = nullptr;
      Sha1Hash hash = Sha1Hash::compute(code.pShaderBytecode, code.BytecodeLength);
      DxvkShaderKey key(module.programInfo().shaderStage(), hash);
      out = module.compile(info, key.toString());
      out->setShaderKey(key);
      return S_OK;
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: cannot use ", what, " shader: ", e.message()));
      return E_INVALIDARG;
    }
  }

  HRESULT D3D12PipelineState::init(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
    compute = true;
    root = static_cast<D3D12RootSignature*>(d.pRootSignature);
    HRESULT hr = compileShader(d.CS, cs, "compute", nullptr);
    return FAILED(hr) ? hr : (cs == nullptr ? E_INVALIDARG : S_OK);
  }

  HRESULT D3D12PipelineState::init(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    root = static_cast<D3D12RootSignature*>(d.pRootSignature);
    if (d.GS.BytecodeLength || d.HS.BytecodeLength || d.DS.BytecodeLength) {
      Logger::err("D3D12: geometry and tessellation shaders are not supported by this Vulkan yet");
      return E_INVALIDARG;
    }
    // DXIL shaders meet their input layout and each other by semantic.
    bool dxil = d.VS.pShaderBytecode && D3D12IsDxil(d.VS.pShaderBytecode, d.VS.BytecodeLength);
    std::vector<D3D12DxilSemantic> layout, vsOutputs;
    for (uint32_t i = 0; i < d.InputLayout.NumElements; i++)
      layout.push_back({ d.InputLayout.pInputElementDescs[i].SemanticName, d.InputLayout.pInputElementDescs[i].SemanticIndex, i });
    D3D12DxilLink vsLink, psLink;
    vsLink.vertexInputs = &layout;
    vsLink.outputs = &vsOutputs;
    psLink.previousOutputs = &vsOutputs;
    psLink.renderTargetMask = (1u << std::min<UINT>(d.NumRenderTargets, 8)) - 1;
    HRESULT hr = compileShader(d.VS, vs, "vertex", &vsLink);
    if (SUCCEEDED(hr)) hr = compileShader(d.PS, ps, "pixel", &psLink);
    if (FAILED(hr)) return hr;
    if (vs == nullptr) return E_INVALIDARG;

    // Input layout, matched against the vertex shader's input signature
    // (a DXIL vertex shader was given the element positions as locations).
    Rc<DxbcIsgn> isgn;
    if (!dxil) {
      DxbcReader reader(reinterpret_cast<const char*>(d.VS.pShaderBytecode), d.VS.BytecodeLength);
      DxbcModule module(reader);
      isgn = module.isgn();
    }
    uint32_t bindMask = 0;
    for (uint32_t i = 0; i < d.InputLayout.NumElements && attrCount < attrs.size(); i++) {
      const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
      const DxbcSgnEntry* entry = isgn != nullptr ? isgn->find(e.SemanticName, e.SemanticIndex, 0) : nullptr;
      if (!entry && !dxil)
        continue;
      DxvkVertexAttribute a;
      a.location = dxil ? i : entry->registerId;
      a.binding = e.InputSlot;
      a.format = m_device->lookupFormat(e.Format, DXGI_VK_FORMAT_MODE_COLOR).Format;
      a.offset = e.AlignedByteOffset;
      if (a.offset == D3D12_APPEND_ALIGNED_ELEMENT) {
        a.offset = 0;
        for (uint32_t j = attrCount; j-- > 0; ) {
          if (attrs[j].binding == a.binding) {
            const DxvkFormatInfo* fi = imageFormatInfo(attrs[j].format);
            a.offset = align(attrs[j].offset + uint32_t(fi->elementSize), 4u);
            break;
          }
        }
      }
      attrs[attrCount++] = a;
      if (!(bindMask & (1u << e.InputSlot))) {
        bindMask |= 1u << e.InputSlot;
        DxvkVertexBinding b;
        b.binding = e.InputSlot;
        b.fetchRate = e.InstanceDataStepRate;
        b.inputRate = e.InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
          ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
        binds[bindCount++] = b;
      }
    }

    stripCut = d.IBStripCutValue;
    ia.primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ia.primitiveRestart = stripCut != D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    ia.patchVertexCount = 0;

    const D3D12_RASTERIZER_DESC& r = d.RasterizerState;
    rs.polygonMode = r.FillMode == D3D12_FILL_MODE_WIREFRAME ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.cullMode = r.CullMode == D3D12_CULL_MODE_FRONT ? VK_CULL_MODE_FRONT_BIT
                : r.CullMode == D3D12_CULL_MODE_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = r.FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthClipEnable = r.DepthClipEnable;
    rs.depthBiasEnable = r.DepthBias != 0 || r.SlopeScaledDepthBias != 0.0f;
    rs.conservativeMode = VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT;
    rs.sampleCount = VkSampleCountFlags(r.ForcedSampleCount);
    depthBias = { float(r.DepthBias), r.SlopeScaledDepthBias, r.DepthBiasClamp };

    ms.sampleMask = d.SampleMask;
    ms.enableAlphaToCoverage = d.BlendState.AlphaToCoverageEnable;

    const D3D12_DEPTH_STENCIL_DESC& z = d.DepthStencilState;
    ds.enableDepthTest = z.DepthEnable;
    ds.enableDepthWrite = z.DepthEnable && z.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL;
    ds.enableStencilTest = z.StencilEnable;
    ds.depthCompareOp = z.DepthEnable ? D3D12CompareOp(z.DepthFunc) : VK_COMPARE_OP_ALWAYS;
    auto stencil = [&] (const D3D12_DEPTH_STENCILOP_DESC& s) {
      VkStencilOpState o;
      o.failOp = D3D12StencilOp(s.StencilFailOp);
      o.passOp = D3D12StencilOp(s.StencilPassOp);
      o.depthFailOp = D3D12StencilOp(s.StencilDepthFailOp);
      o.compareOp = D3D12CompareOp(s.StencilFunc);
      o.compareMask = z.StencilReadMask;
      o.writeMask = z.StencilWriteMask;
      o.reference = 0;
      return o;
    };
    ds.stencilOpFront = stencil(z.FrontFace);
    ds.stencilOpBack = stencil(z.BackFace);

    const D3D12_BLEND_DESC& bl = d.BlendState;
    lo.enableLogicOp = bl.RenderTarget[0].LogicOpEnable;
    lo.logicOp = D3D12LogicOp(bl.RenderTarget[0].LogicOp);
    for (uint32_t i = 0; i < 8; i++) {
      const D3D12_RENDER_TARGET_BLEND_DESC& t = bl.RenderTarget[bl.IndependentBlendEnable ? i : 0];
      DxvkBlendMode& m = blend[i];
      m.enableBlending = t.BlendEnable;
      m.colorSrcFactor = D3D12BlendFactor(t.SrcBlend, false);
      m.colorDstFactor = D3D12BlendFactor(t.DestBlend, false);
      m.colorBlendOp = D3D12BlendOp(t.BlendOp);
      m.alphaSrcFactor = D3D12BlendFactor(t.SrcBlendAlpha, true);
      m.alphaDstFactor = D3D12BlendFactor(t.DestBlendAlpha, true);
      m.alphaBlendOp = D3D12BlendOp(t.BlendOpAlpha);
      m.writeMask = t.RenderTargetWriteMask;
    }
    return S_OK;
  }

  // ================================================================ device
  D3D12Device::D3D12Device(IDXGIAdapter* adapter, const Rc<DxvkInstance>& instance,
      const Rc<DxvkAdapter>& dxvkAdapter, const Rc<DxvkDevice>& device, D3D_FEATURE_LEVEL fl)
  : m_adapter(adapter), m_instance(instance), m_dxvkAdapter(dxvkAdapter), m_dxvkDevice(device),
    m_featureLevel(fl), m_formats(dxvkAdapter) {
    D3D11Options options(m_dxvkDevice->instance()->config(), m_dxvkDevice);
    m_dxbcOptions = DxbcOptions(m_dxvkDevice, options);
    m_initContext = m_dxvkDevice->createContext();
    m_initContext->beginRecording(m_dxvkDevice->createCommandList());
  }

  D3D12Device::~D3D12Device() {
    flushInit();
    m_dxvkDevice->waitForIdle();
  }

  HRESULT D3D12Device::notImpl(const char* what) {
    Logger::warn(str::format("D3D12: ", what, " is not supported yet"));
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12Device)
     || riid == __uuidof(ID3D12Device1) || riid == __uuidof(ID3D12Device2) || riid == __uuidof(ID3D12Device3)
     || riid == __uuidof(ID3D12Device4) || riid == __uuidof(ID3D12Device5)) {
      *ppv = ref(this);
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  UINT64 D3D12Device::allocVa(UINT64 size, D3D12Resource* res) {
    std::lock_guard<std::mutex> lock(m_vaMutex);
    UINT64 va = m_vaNext;
    m_vaNext += align(size, 65536);
    m_vaMap[va] = { size, res };
    return va;
  }

  void D3D12Device::freeVa(UINT64 va) {
    std::lock_guard<std::mutex> lock(m_vaMutex);
    m_vaMap.erase(va);
  }

  D3D12Resource* D3D12Device::findVa(UINT64 va, UINT64* offset) {
    std::lock_guard<std::mutex> lock(m_vaMutex);
    auto it = m_vaMap.upper_bound(va);
    if (it == m_vaMap.begin())
      return nullptr;
    --it;
    if (va >= it->first + it->second.first)
      return nullptr;
    *offset = va - it->first;
    return it->second.second;
  }

  DxvkBufferSlice D3D12Device::sliceVa(UINT64 va, UINT64 size) {
    UINT64 offset = 0;
    D3D12Resource* r = va ? findVa(va, &offset) : nullptr;
    if (!r)
      return DxvkBufferSlice();
    UINT64 avail = r->buffer()->info().size - offset;
    return DxvkBufferSlice(r->buffer(), offset, size ? std::min(size, avail) : avail);
  }

  void D3D12Device::initImage(const Rc<DxvkImage>& image) {
    std::lock_guard<std::mutex> lock(m_initMutex);
    VkImageSubresourceRange range;
    range.aspectMask = imageFormatInfo(image->info().format)->aspectMask;
    range.baseMipLevel = 0;
    range.levelCount = image->info().mipLevels;
    range.baseArrayLayer = 0;
    range.layerCount = image->info().numLayers;
    m_initContext->initImage(image, range, VK_IMAGE_LAYOUT_UNDEFINED);
    m_initPending = true;
  }

  void D3D12Device::flushInit() {
    std::lock_guard<std::mutex> lock(m_initMutex);
    if (!m_initPending)
      return;
    m_initContext->flushCommandList();
    m_initPending = false;
  }

  Rc<DxvkSampler> D3D12Device::createSampler(const D3D12_SAMPLER_DESC& desc) {
    DxvkSamplerCreateInfo info;
    const uint32_t f = uint32_t(desc.Filter);
    info.magFilter = (f & 0x04) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = (f & 0x10) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = (f & 0x01) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.mipmapLodBias = desc.MipLODBias;
    info.mipmapLodMin = desc.MinLOD;
    info.mipmapLodMax = desc.MaxLOD;
    info.useAnisotropy = (f & 0x40) ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = float(std::min(std::max(desc.MaxAnisotropy, 1u), 16u));
    info.addressModeU = D3D12AddressMode(desc.AddressU);
    info.addressModeV = D3D12AddressMode(desc.AddressV);
    info.addressModeW = D3D12AddressMode(desc.AddressW);
    info.compareToDepth = (f & 0x80) ? VK_TRUE : VK_FALSE;
    info.compareOp = D3D12CompareOp(desc.ComparisonFunc);
    for (uint32_t i = 0; i < 4; i++)
      info.borderColor.float32[i] = desc.BorderColor[i];
    info.usePixelCoord = VK_FALSE;
    info.nonSeamless = VK_FALSE;
    if (!m_dxvkDevice->features().core.features.samplerAnisotropy)
      info.useAnisotropy = VK_FALSE;
    return m_dxvkDevice->createSampler(info);
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppCommandQueue) {
    if (!pDesc) return E_INVALIDARG;
    try {
      Com<D3D12CommandQueue> q = new D3D12CommandQueue(this, *pDesc);
      return ppCommandQueue ? q->QueryInterface(riid, ppCommandQueue) : S_FALSE;
    } catch (const DxvkError& e) {
      Logger::err(e.message());
      return E_FAIL;
    }
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** ppCommandAllocator) {
    Com<D3D12CommandAllocator> a = new D3D12CommandAllocator(this, type);
    return ppCommandAllocator ? a->QueryInterface(riid, ppCommandAllocator) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) {
    if (!pDesc) return E_INVALIDARG;
    Com<D3D12PipelineState> p = new D3D12PipelineState(this);
    HRESULT hr = p->init(*pDesc);
    if (FAILED(hr)) return hr;
    return ppPipelineState ? p->QueryInterface(riid, ppPipelineState) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) {
    if (!pDesc) return E_INVALIDARG;
    Com<D3D12PipelineState> p = new D3D12PipelineState(this);
    HRESULT hr = p->init(*pDesc);
    if (FAILED(hr)) return hr;
    return ppPipelineState ? p->QueryInterface(riid, ppPipelineState) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator*, ID3D12PipelineState* pInitialState, REFIID riid, void** ppCommandList) {
    Com<D3D12CommandList> l = new D3D12CommandList(this, type, pInitialState);
    return ppCommandList ? l->QueryInterface(riid, ppCommandList) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CheckFeatureSupport(D3D12_FEATURE Feature, void* pData, UINT size) {
    switch (Feature) {
      case D3D12_FEATURE_D3D12_OPTIONS: {
        if (size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)) return E_INVALIDARG;
        auto* o = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(pData);
        *o = { };
        o->ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        o->TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
        o->ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1;
        o->MinPrecisionSupport = D3D12_SHADER_MIN_PRECISION_SUPPORT_NONE;
        o->DoublePrecisionFloatShaderOps = m_dxvkDevice->features().core.features.shaderFloat64;
        o->TypedUAVLoadAdditionalFormats = m_dxvkDevice->features().core.features.shaderStorageImageReadWithoutFormat;
        o->CrossNodeSharingTier = D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        o->MaxGPUVirtualAddressBitsPerResource = 40;
        return S_OK;
      }
      case D3D12_FEATURE_ARCHITECTURE: {
        if (size != sizeof(D3D12_FEATURE_DATA_ARCHITECTURE)) return E_INVALIDARG;
        auto* a = static_cast<D3D12_FEATURE_DATA_ARCHITECTURE*>(pData);
        a->TileBasedRenderer = FALSE;
        a->UMA = TRUE;
        a->CacheCoherentUMA = TRUE;
        return S_OK;
      }
      case D3D12_FEATURE_FEATURE_LEVELS: {
        if (size != sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) return E_INVALIDARG;
        auto* f = static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(pData);
        f->MaxSupportedFeatureLevel = D3D_FEATURE_LEVEL(0);
        for (UINT i = 0; i < f->NumFeatureLevels; i++) {
          if (f->pFeatureLevelsRequested[i] <= m_featureLevel && f->pFeatureLevelsRequested[i] > f->MaxSupportedFeatureLevel)
            f->MaxSupportedFeatureLevel = f->pFeatureLevelsRequested[i];
        }
        return S_OK;
      }
      case D3D12_FEATURE_SHADER_MODEL: {
        if (size != sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) return E_INVALIDARG;
        auto* s = static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(pData);
        s->HighestShaderModel = D3D_SHADER_MODEL_5_1;   // DXIL (6.x) comes with the DXIL path
        return S_OK;
      }
      case D3D12_FEATURE_ROOT_SIGNATURE: {
        if (size != sizeof(D3D12_FEATURE_DATA_ROOT_SIGNATURE)) return E_INVALIDARG;
        auto* r = static_cast<D3D12_FEATURE_DATA_ROOT_SIGNATURE*>(pData);
        r->HighestVersion = std::min(r->HighestVersion, D3D_ROOT_SIGNATURE_VERSION_1_1);
        return S_OK;
      }
      case D3D12_FEATURE_FORMAT_SUPPORT: {
        if (size != sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT)) return E_INVALIDARG;
        auto* f = static_cast<D3D12_FEATURE_DATA_FORMAT_SUPPORT*>(pData);
        VkFormat vf = lookupFormat(f->Format, DXGI_VK_FORMAT_MODE_ANY).Format;
        f->Support1 = D3D12_FORMAT_SUPPORT1_NONE;
        f->Support2 = D3D12_FORMAT_SUPPORT2_NONE;
        if (f->Format == DXGI_FORMAT_UNKNOWN) {
          f->Support1 = D3D12_FORMAT_SUPPORT1_BUFFER;
          return S_OK;
        }
        if (vf == VK_FORMAT_UNDEFINED)
          return E_FAIL;
        VkFormatProperties p = m_dxvkAdapter->formatProperties(vf);
        VkFormatFeatureFlags t = p.optimalTilingFeatures, b = p.bufferFeatures;
        if (b & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER;
        if (b) f->Support1 |= D3D12_FORMAT_SUPPORT1_BUFFER;
        if (f->Format == DXGI_FORMAT_R16_UINT || f->Format == DXGI_FORMAT_R32_UINT) f->Support1 |= D3D12_FORMAT_SUPPORT1_IA_INDEX_BUFFER;
        if (t) f->Support1 |= D3D12_FORMAT_SUPPORT1_TEXTURE1D | D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_TEXTURE3D | D3D12_FORMAT_SUPPORT1_TEXTURECUBE | D3D12_FORMAT_SUPPORT1_MIP;
        if (t & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_SHADER_LOAD | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
        if (t & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET;
        if (t & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_BLENDABLE;
        if (t & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL;
        if (t & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) f->Support1 |= D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
        if (f->Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) f->Support1 |= D3D12_FORMAT_SUPPORT1_DISPLAY;
        return S_OK;
      }
      case D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS: {
        if (size != sizeof(D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS)) return E_INVALIDARG;
        auto* m = static_cast<D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS*>(pData);
        m->NumQualityLevels = (m->SampleCount == 1 || m->SampleCount == 4) ? 1 : 0;
        return S_OK;
      }
      case D3D12_FEATURE_FORMAT_INFO: {
        if (size != sizeof(D3D12_FEATURE_DATA_FORMAT_INFO)) return E_INVALIDARG;
        auto* f = static_cast<D3D12_FEATURE_DATA_FORMAT_INFO*>(pData);
        f->PlaneCount = 1;
        VkFormat vf = lookupFormat(f->Format, DXGI_VK_FORMAT_MODE_ANY).Format;
        if (vf != VK_FORMAT_UNDEFINED) {
          VkImageAspectFlags a = imageFormatInfo(vf)->aspectMask;
          if ((a & VK_IMAGE_ASPECT_DEPTH_BIT) && (a & VK_IMAGE_ASPECT_STENCIL_BIT))
            f->PlaneCount = 2;
        }
        return S_OK;
      }
      case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: {
        if (size != sizeof(D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT)) return E_INVALIDARG;
        auto* g = static_cast<D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT*>(pData);
        g->MaxGPUVirtualAddressBitsPerResource = 40;
        g->MaxGPUVirtualAddressBitsPerProcess = 40;
        return S_OK;
      }
      // stage 79: what later D3D12 asks, answered with what Proxima really has
      case D3D12_FEATURE_D3D12_OPTIONS1: {
        if (size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1)) return E_INVALIDARG;
        auto* o = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS1*>(pData);
        *o = { };
        o->WaveLaneCountMin = o->WaveLaneCountMax = 4;   // SwiftShader runs four lanes at a time
        o->TotalLaneCount = 4;
        o->ExpandedComputeResourceStates = TRUE;
        return S_OK;
      }
      case D3D12_FEATURE_D3D12_OPTIONS2:
      case D3D12_FEATURE_D3D12_OPTIONS3:
      case D3D12_FEATURE_D3D12_OPTIONS4:
      case D3D12_FEATURE_D3D12_OPTIONS5:
      case D3D12_FEATURE_D3D12_OPTIONS6:
      case D3D12_FEATURE_D3D12_OPTIONS7: {
        // no depth bounds tier, no view instancing, no ray tracing, no mesh shaders, no VRS
        size_t want = Feature == D3D12_FEATURE_D3D12_OPTIONS2 ? sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS2)
          : Feature == D3D12_FEATURE_D3D12_OPTIONS3 ? sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS3)
          : Feature == D3D12_FEATURE_D3D12_OPTIONS4 ? sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4)
          : Feature == D3D12_FEATURE_D3D12_OPTIONS5 ? sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS5)
          : Feature == D3D12_FEATURE_D3D12_OPTIONS6 ? sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS6)
          : sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS7);
        if (size != want) return E_INVALIDARG;
        std::memset(pData, 0, want);
        if (Feature == D3D12_FEATURE_D3D12_OPTIONS2)
          static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS2*>(pData)->DepthBoundsTestSupported = m_dxvkDevice->features().core.features.depthBounds;
        if (Feature == D3D12_FEATURE_D3D12_OPTIONS3) {
          auto* o = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS3*>(pData);
          o->CopyQueueTimestampQueriesSupported = TRUE;
          o->CastingFullyTypedFormatSupported = TRUE;
          o->WriteBufferImmediateSupportFlags = D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT | D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE | D3D12_COMMAND_LIST_SUPPORT_FLAG_COPY;
        }
        if (Feature == D3D12_FEATURE_D3D12_OPTIONS5) {
          auto* o = static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS5*>(pData);
          o->RenderPassesTier = D3D12_RENDER_PASS_TIER_0;
          o->RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
        }
        return S_OK;
      }
      case D3D12_FEATURE_ARCHITECTURE1: {
        if (size != sizeof(D3D12_FEATURE_DATA_ARCHITECTURE1)) return E_INVALIDARG;
        auto* a = static_cast<D3D12_FEATURE_DATA_ARCHITECTURE1*>(pData);
        a->TileBasedRenderer = FALSE;
        a->UMA = TRUE;
        a->CacheCoherentUMA = TRUE;
        a->IsolatedMMU = TRUE;
        return S_OK;
      }
      case D3D12_FEATURE_SHADER_CACHE: {
        if (size != sizeof(D3D12_FEATURE_DATA_SHADER_CACHE)) return E_INVALIDARG;
        static_cast<D3D12_FEATURE_DATA_SHADER_CACHE*>(pData)->SupportFlags = D3D12_SHADER_CACHE_SUPPORT_NONE;
        return S_OK;
      }
      case D3D12_FEATURE_COMMAND_QUEUE_PRIORITY: {
        if (size != sizeof(D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY)) return E_INVALIDARG;
        auto* q = static_cast<D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY*>(pData);
        q->PriorityForTypeIsSupported = q->Priority == D3D12_COMMAND_QUEUE_PRIORITY_NORMAL || q->Priority == D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
        return S_OK;
      }
      case D3D12_FEATURE_EXISTING_HEAPS: {
        if (size != sizeof(D3D12_FEATURE_DATA_EXISTING_HEAPS)) return E_INVALIDARG;
        static_cast<D3D12_FEATURE_DATA_EXISTING_HEAPS*>(pData)->Supported = FALSE;
        return S_OK;
      }
      default:
        Logger::warn(str::format("D3D12: CheckFeatureSupport: feature ", uint32_t(Feature), " not answered yet"));
        return E_INVALIDARG;
    }
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap) {
    if (!pDesc) return E_INVALIDARG;
    Com<D3D12DescriptorHeap> h = new D3D12DescriptorHeap(this, *pDesc);
    return ppvHeap ? h->QueryInterface(riid, ppvHeap) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateRootSignature(UINT, const void* pBlob, SIZE_T size, REFIID riid, void** ppvRootSignature) {
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    std::vector<uint8_t> storage;
    HRESULT hr = D3D12ParseRootSignature(pBlob, size, &desc, storage);
    if (FAILED(hr)) return hr;
    try {
      Com<D3D12RootSignature> r = new D3D12RootSignature(this, desc);
      return ppvRootSignature ? r->QueryInterface(riid, ppvRootSignature) : S_FALSE;
    } catch (const DxvkError& e) {
      Logger::err(e.message());
      return E_INVALIDARG;
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Cbv;
    if (pDesc)
      d.slice = sliceVa(pDesc->BufferLocation, pDesc->SizeInBytes);
  }

  static VkImageViewType ViewTypeFor(D3D12_SRV_DIMENSION dim) {
    switch (dim) {
      case D3D12_SRV_DIMENSION_TEXTURE1D:        return VK_IMAGE_VIEW_TYPE_1D;
      case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:   return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
      case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
      case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      case D3D12_SRV_DIMENSION_TEXTURE3D:        return VK_IMAGE_VIEW_TYPE_3D;
      case D3D12_SRV_DIMENSION_TEXTURECUBE:      return VK_IMAGE_VIEW_TYPE_CUBE;
      case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
      default:                                   return VK_IMAGE_VIEW_TYPE_2D;
    }
  }

  static D3D12_SRV_DIMENSION DefaultSrvDim(const D3D12_RESOURCE_DESC& r) {
    switch (r.Dimension) {
      case D3D12_RESOURCE_DIMENSION_BUFFER:    return D3D12_SRV_DIMENSION_BUFFER;
      case D3D12_RESOURCE_DIMENSION_TEXTURE1D: return r.DepthOrArraySize > 1 ? D3D12_SRV_DIMENSION_TEXTURE1DARRAY : D3D12_SRV_DIMENSION_TEXTURE1D;
      case D3D12_RESOURCE_DIMENSION_TEXTURE3D: return D3D12_SRV_DIMENSION_TEXTURE3D;
      default:
        if (r.SampleDesc.Count > 1) return r.DepthOrArraySize > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY : D3D12_SRV_DIMENSION_TEXTURE2DMS;
        return r.DepthOrArraySize > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DARRAY : D3D12_SRV_DIMENSION_TEXTURE2D;
    }
  }

  // Fills a buffer view for SRVs and UAVs on buffers.
  static void MakeBufferView(D3D12Device* dev, D3D12Resource* res, DXGI_FORMAT format, UINT64 first, UINT num,
      UINT stride, bool raw, D3D12Descriptor& d) {
    DxvkBufferViewCreateInfo v;
    UINT64 elem;
    if (raw) { v.format = VK_FORMAT_R32_UINT; elem = 4; }
    else if (stride) { v.format = VK_FORMAT_R32_UINT; elem = stride; }
    else {
      v.format = dev->lookupFormat(format, DXGI_VK_FORMAT_MODE_COLOR).Format;
      elem = v.format != VK_FORMAT_UNDEFINED ? imageFormatInfo(v.format)->elementSize : 4;
    }
    v.rangeOffset = first * elem;
    v.rangeLength = UINT64(num) * elem;
    UINT64 size = res->buffer()->info().size;
    if (v.rangeOffset >= size) return;
    v.rangeLength = std::min(v.rangeLength, size - v.rangeOffset);
    d.bufferView = dev->dxvk()->createBufferView(res->buffer(), v);
    d.slice = DxvkBufferSlice(res->buffer(), v.rangeOffset, v.rangeLength);
  }

  void STDMETHODCALLTYPE D3D12Device::CreateShaderResourceView(ID3D12Resource* pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Srv;
    auto* res = static_cast<D3D12Resource*>(pResource);
    if (!res) return;
    d.resource = res;
    const D3D12_RESOURCE_DESC& rd = res->desc();
    D3D12_SRV_DIMENSION dim = pDesc ? pDesc->ViewDimension : DefaultSrvDim(rd);
    DXGI_FORMAT fmt = pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN ? pDesc->Format : rd.Format;
    try {
      if (dim == D3D12_SRV_DIMENSION_BUFFER) {
        if (pDesc)
          MakeBufferView(this, res, fmt, pDesc->Buffer.FirstElement, pDesc->Buffer.NumElements,
            pDesc->Buffer.StructureByteStride, pDesc->Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW, d);
        return;
      }
      DXGI_VK_FORMAT_INFO fi = lookupFormat(fmt, DXGI_VK_FORMAT_MODE_COLOR);
      DxvkImageViewCreateInfo v;
      v.type = ViewTypeFor(dim);
      v.format = fi.Format;
      v.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
      v.aspect = fi.Aspect;
      v.swizzle = fi.Swizzle;
      if (v.aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
        v.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
      v.minLevel = 0; v.numLevels = res->mipLevels();
      v.minLayer = 0; v.numLayers = res->layers();
      if (pDesc) {
        auto mips = [&] (UINT most, UINT levels) {
          v.minLevel = most;
          v.numLevels = levels == UINT(-1) ? res->mipLevels() - most : levels;
        };
        switch (dim) {
          case D3D12_SRV_DIMENSION_TEXTURE1D: mips(pDesc->Texture1D.MostDetailedMip, pDesc->Texture1D.MipLevels); v.numLayers = 1; break;
          case D3D12_SRV_DIMENSION_TEXTURE1DARRAY: mips(pDesc->Texture1DArray.MostDetailedMip, pDesc->Texture1DArray.MipLevels);
            v.minLayer = pDesc->Texture1DArray.FirstArraySlice; v.numLayers = pDesc->Texture1DArray.ArraySize; break;
          case D3D12_SRV_DIMENSION_TEXTURE2D: mips(pDesc->Texture2D.MostDetailedMip, pDesc->Texture2D.MipLevels); v.numLayers = 1; break;
          case D3D12_SRV_DIMENSION_TEXTURE2DARRAY: mips(pDesc->Texture2DArray.MostDetailedMip, pDesc->Texture2DArray.MipLevels);
            v.minLayer = pDesc->Texture2DArray.FirstArraySlice; v.numLayers = pDesc->Texture2DArray.ArraySize; break;
          case D3D12_SRV_DIMENSION_TEXTURE2DMS: v.numLevels = 1; v.numLayers = 1; break;
          case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY: v.numLevels = 1;
            v.minLayer = pDesc->Texture2DMSArray.FirstArraySlice; v.numLayers = pDesc->Texture2DMSArray.ArraySize; break;
          case D3D12_SRV_DIMENSION_TEXTURE3D: mips(pDesc->Texture3D.MostDetailedMip, pDesc->Texture3D.MipLevels); break;
          case D3D12_SRV_DIMENSION_TEXTURECUBE: mips(pDesc->TextureCube.MostDetailedMip, pDesc->TextureCube.MipLevels);
            v.numLayers = 6; break;
          case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY: mips(pDesc->TextureCubeArray.MostDetailedMip, pDesc->TextureCubeArray.MipLevels);
            v.minLayer = pDesc->TextureCubeArray.First2DArrayFace; v.numLayers = pDesc->TextureCubeArray.NumCubes * 6; break;
          default: break;
        }
      } else if (dim == D3D12_SRV_DIMENSION_TEXTURE1D || dim == D3D12_SRV_DIMENSION_TEXTURE2D || dim == D3D12_SRV_DIMENSION_TEXTURE2DMS) {
        v.numLayers = 1;
      }
      d.image = m_dxvkDevice->createImageView(res->image(), v);
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: CreateShaderResourceView: ", e.message()));
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CreateUnorderedAccessView(ID3D12Resource* pResource, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Uav;
    auto* res = static_cast<D3D12Resource*>(pResource);
    if (!res) return;
    d.resource = res;
    const D3D12_RESOURCE_DESC& rd = res->desc();
    DXGI_FORMAT fmt = pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN ? pDesc->Format : rd.Format;
    try {
      if (rd.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (pDesc)
          MakeBufferView(this, res, fmt, pDesc->Buffer.FirstElement, pDesc->Buffer.NumElements,
            pDesc->Buffer.StructureByteStride, pDesc->Buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW, d);
        return;
      }
      DXGI_VK_FORMAT_INFO fi = lookupFormat(fmt, DXGI_VK_FORMAT_MODE_RAW);
      DxvkImageViewCreateInfo v;
      v.format = fi.Format;
      v.usage = VK_IMAGE_USAGE_STORAGE_BIT;
      v.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
      v.numLevels = 1;
      D3D12_UAV_DIMENSION dim = pDesc ? pDesc->ViewDimension
        : rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? D3D12_UAV_DIMENSION_TEXTURE3D
        : rd.DepthOrArraySize > 1 ? D3D12_UAV_DIMENSION_TEXTURE2DARRAY : D3D12_UAV_DIMENSION_TEXTURE2D;
      v.minLevel = 0; v.minLayer = 0; v.numLayers = 1;
      switch (dim) {
        case D3D12_UAV_DIMENSION_TEXTURE1D: v.type = VK_IMAGE_VIEW_TYPE_1D; if (pDesc) v.minLevel = pDesc->Texture1D.MipSlice; break;
        case D3D12_UAV_DIMENSION_TEXTURE1DARRAY: v.type = VK_IMAGE_VIEW_TYPE_1D_ARRAY;
          if (pDesc) { v.minLevel = pDesc->Texture1DArray.MipSlice; v.minLayer = pDesc->Texture1DArray.FirstArraySlice; v.numLayers = pDesc->Texture1DArray.ArraySize; }
          else v.numLayers = res->layers(); break;
        case D3D12_UAV_DIMENSION_TEXTURE2DARRAY: v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
          if (pDesc) { v.minLevel = pDesc->Texture2DArray.MipSlice; v.minLayer = pDesc->Texture2DArray.FirstArraySlice; v.numLayers = pDesc->Texture2DArray.ArraySize; }
          else v.numLayers = res->layers(); break;
        case D3D12_UAV_DIMENSION_TEXTURE3D: v.type = VK_IMAGE_VIEW_TYPE_3D; if (pDesc) v.minLevel = pDesc->Texture3D.MipSlice; break;
        default: v.type = VK_IMAGE_VIEW_TYPE_2D; if (pDesc) v.minLevel = pDesc->Texture2D.MipSlice; break;
      }
      d.image = m_dxvkDevice->createImageView(res->image(), v);
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: CreateUnorderedAccessView: ", e.message()));
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CreateRenderTargetView(ID3D12Resource* pResource, const D3D12_RENDER_TARGET_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Rtv;
    auto* res = static_cast<D3D12Resource*>(pResource);
    if (!res || res->isBuffer()) return;
    d.resource = res;
    DXGI_FORMAT fmt = pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN ? pDesc->Format : res->desc().Format;
    DxvkImageViewCreateInfo v;
    v.format = lookupFormat(fmt, DXGI_VK_FORMAT_MODE_COLOR).Format;
    v.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    v.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    v.numLevels = 1;
    v.minLevel = 0; v.minLayer = 0; v.numLayers = 1;
    v.type = VK_IMAGE_VIEW_TYPE_2D;
    if (pDesc) {
      switch (pDesc->ViewDimension) {
        case D3D12_RTV_DIMENSION_TEXTURE1D: v.type = VK_IMAGE_VIEW_TYPE_1D; v.minLevel = pDesc->Texture1D.MipSlice; break;
        case D3D12_RTV_DIMENSION_TEXTURE2D: v.minLevel = pDesc->Texture2D.MipSlice; break;
        case D3D12_RTV_DIMENSION_TEXTURE2DARRAY: v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; v.minLevel = pDesc->Texture2DArray.MipSlice;
          v.minLayer = pDesc->Texture2DArray.FirstArraySlice; v.numLayers = pDesc->Texture2DArray.ArraySize; break;
        case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY: v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
          v.minLayer = pDesc->Texture2DMSArray.FirstArraySlice; v.numLayers = pDesc->Texture2DMSArray.ArraySize; break;
        case D3D12_RTV_DIMENSION_TEXTURE3D: v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; v.minLevel = pDesc->Texture3D.MipSlice;
          v.minLayer = pDesc->Texture3D.FirstWSlice; v.numLayers = pDesc->Texture3D.WSize == UINT(-1) ? 1 : pDesc->Texture3D.WSize; break;
        default: break;
      }
    } else if (res->layers() > 1) {
      v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      v.numLayers = res->layers();
    }
    try {
      d.image = m_dxvkDevice->createImageView(res->image(), v);
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: CreateRenderTargetView: ", e.message()));
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CreateDepthStencilView(ID3D12Resource* pResource, const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Dsv;
    auto* res = static_cast<D3D12Resource*>(pResource);
    if (!res || res->isBuffer()) return;
    d.resource = res;
    DXGI_FORMAT fmt = pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN ? pDesc->Format : res->desc().Format;
    DXGI_VK_FORMAT_INFO fi = lookupFormat(fmt, DXGI_VK_FORMAT_MODE_DEPTH);
    DxvkImageViewCreateInfo v;
    v.format = fi.Format;
    v.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    v.aspect = imageFormatInfo(fi.Format)->aspectMask;
    v.numLevels = 1;
    v.minLevel = 0; v.minLayer = 0; v.numLayers = 1;
    v.type = VK_IMAGE_VIEW_TYPE_2D;
    if (pDesc) {
      switch (pDesc->ViewDimension) {
        case D3D12_DSV_DIMENSION_TEXTURE2D: v.minLevel = pDesc->Texture2D.MipSlice; break;
        case D3D12_DSV_DIMENSION_TEXTURE2DARRAY: v.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; v.minLevel = pDesc->Texture2DArray.MipSlice;
          v.minLayer = pDesc->Texture2DArray.FirstArraySlice; v.numLayers = pDesc->Texture2DArray.ArraySize; break;
        default: break;
      }
    }
    try {
      d.image = m_dxvkDevice->createImageView(res->image(), v);
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: CreateDepthStencilView: ", e.message()));
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CreateSampler(const D3D12_SAMPLER_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12Descriptor& d = *DescFromCpu(dst);
    d = D3D12Descriptor();
    d.type = D3D12DescType::Sampler;
    if (pDesc)
      d.sampler = createSampler(*pDesc);
  }

  void STDMETHODCALLTYPE D3D12Device::CopyDescriptors(UINT numDst, const D3D12_CPU_DESCRIPTOR_HANDLE* dstStarts, const UINT* dstSizes,
      UINT numSrc, const D3D12_CPU_DESCRIPTOR_HANDLE* srcStarts, const UINT* srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE) {
    UINT di = 0, dk = 0;
    for (UINT si = 0; si < numSrc; si++) {
      UINT n = srcSizes ? srcSizes[si] : 1;
      for (UINT sk = 0; sk < n; sk++) {
        while (di < numDst && dk >= (dstSizes ? dstSizes[di] : 1)) { di++; dk = 0; }
        if (di >= numDst) return;
        DescFromCpu(dstStarts[di])[dk++] = DescFromCpu(srcStarts[si])[sk];
      }
    }
  }

  void STDMETHODCALLTYPE D3D12Device::CopyDescriptorsSimple(UINT n, D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE) {
    D3D12Descriptor* d = DescFromCpu(dst);
    D3D12Descriptor* s = DescFromCpu(src);
    for (UINT i = 0; i < n; i++)
      d[i] = s[i];
  }

  D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE D3D12Device::GetResourceAllocationInfo(D3D12_RESOURCE_ALLOCATION_INFO* ret, UINT, UINT num, const D3D12_RESOURCE_DESC* descs) {
    UINT64 total = 0;
    for (UINT i = 0; i < num; i++) {
      UINT64 bytes = 0;
      GetCopyableFootprints(&descs[i], 0, descs[i].Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? 1
        : std::max<UINT>(descs[i].MipLevels, 1) * (descs[i].Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : descs[i].DepthOrArraySize),
        0, nullptr, nullptr, nullptr, &bytes);
      total = align(total, 65536) + bytes;
    }
    ret->SizeInBytes = align(std::max<UINT64>(total, 1), 65536);
    ret->Alignment = 65536;
    return ret;
  }

  D3D12_HEAP_PROPERTIES* STDMETHODCALLTYPE D3D12Device::GetCustomHeapProperties(D3D12_HEAP_PROPERTIES* ret, UINT, D3D12_HEAP_TYPE type) {
    *ret = { };
    ret->Type = D3D12_HEAP_TYPE_CUSTOM;
    ret->CPUPageProperty = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE
      : type == D3D12_HEAP_TYPE_READBACK ? D3D12_CPU_PAGE_PROPERTY_WRITE_BACK : D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    ret->MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    ret->CreationNodeMask = ret->VisibleNodeMask = 1;
    return ret;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommittedResource(const D3D12_HEAP_PROPERTIES* pHeap, D3D12_HEAP_FLAGS flags,
      const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID riid, void** ppvResource) {
    if (!pHeap || !pDesc) return E_INVALIDARG;
    try {
      Com<D3D12Resource> r = new D3D12Resource(this, *pHeap, flags, *pDesc);
      return ppvResource ? r->QueryInterface(riid, ppvResource) : S_FALSE;
    } catch (const DxvkError& e) {
      Logger::err(str::format("D3D12: CreateCommittedResource: ", e.message()));
      return E_OUTOFMEMORY;
    }
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateFence(UINT64 InitialValue, D3D12_FENCE_FLAGS, REFIID riid, void** ppFence) {
    Com<D3D12Fence> f = new D3D12Fence(this, InitialValue);
    return ppFence ? f->QueryInterface(riid, ppFence) : S_FALSE;
  }

  void STDMETHODCALLTYPE D3D12Device::GetCopyableFootprints(const D3D12_RESOURCE_DESC* r, UINT first, UINT num, UINT64 base,
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* rows, UINT64* rowSizes, UINT64* totalBytes) {
    if (r->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
      if (layouts) {
        layouts[0].Offset = base;
        layouts[0].Footprint = { DXGI_FORMAT_UNKNOWN, UINT(r->Width), 1, 1, UINT(align(r->Width, 256)) };
      }
      if (rows) rows[0] = 1;
      if (rowSizes) rowSizes[0] = r->Width;
      if (totalBytes) *totalBytes = r->Width;
      return;
    }
    VkFormat vf = lookupFormat(r->Format, (r->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
      ? DXGI_VK_FORMAT_MODE_DEPTH : DXGI_VK_FORMAT_MODE_ANY).Format;
    const DxvkFormatInfo* fi = vf != VK_FORMAT_UNDEFINED ? imageFormatInfo(vf) : nullptr;
    UINT mips = std::max<UINT>(r->MipLevels, 1);
    UINT64 offset = 0, total = 0;
    for (UINT i = 0; i < num; i++) {
      UINT sub = first + i;
      UINT mip = sub % mips;
      UINT w = std::max<UINT>(UINT(r->Width) >> mip, 1);
      UINT h = std::max<UINT>(r->Height >> mip, 1);
      UINT dep = r->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? std::max<UINT>(r->DepthOrArraySize >> mip, 1) : 1;
      UINT bw = fi ? fi->blockSize.width : 1, bh = fi ? fi->blockSize.height : 1;
      UINT64 elem = fi ? fi->elementSize : 4;
      if (fi && (fi->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) && (fi->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT))
        elem = 4;   // one plane at a time
      UINT bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
      UINT64 rowSize = bx * elem;
      UINT64 pitch = align(rowSize, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
      offset = align(offset, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
      if (layouts) {
        layouts[i].Offset = base + offset;
        layouts[i].Footprint = { r->Format, w, h, dep, UINT(pitch) };
      }
      if (rows) rows[i] = by;
      if (rowSizes) rowSizes[i] = rowSize;
      total = offset + pitch * (UINT64(by) * dep - 1) + rowSize;
      offset += pitch * by * dep;
    }
    if (totalBytes) *totalBytes = total;
  }

  LUID* STDMETHODCALLTYPE D3D12Device::GetAdapterLuid(LUID* ret) {
    DXGI_ADAPTER_DESC desc;
    *ret = { };
    if (m_adapter != nullptr && SUCCEEDED(m_adapter->GetDesc(&desc)))
      *ret = desc.AdapterLuid;
    return ret;
  }


  // ================================================================ stage 79: heaps, queries, indirect, newer devices
  HRESULT STDMETHODCALLTYPE D3D12Heap::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12Heap) });
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateHeap(const D3D12_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap) {
    if (!pDesc || !pDesc->SizeInBytes) return E_INVALIDARG;
    Com<D3D12Heap> h = new D3D12Heap(this, *pDesc);
    return ppvHeap ? h->QueryInterface(riid, ppvHeap) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreatePlacedResource(ID3D12Heap* pHeap, UINT64 offset, const D3D12_RESOURCE_DESC* pDesc,
      D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear, REFIID riid, void** ppvResource) {
    if (!pHeap || !pDesc) return E_INVALIDARG;
    const D3D12_HEAP_DESC& hd = static_cast<D3D12Heap*>(pHeap)->desc();
    if (offset >= hd.SizeInBytes) return E_INVALIDARG;
    // the heap's type and flags, as a committed resource would have them
    D3D12_HEAP_FLAGS flags = hd.Flags & ~(D3D12_HEAP_FLAG_DENY_BUFFERS | D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES | D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES);
    return CreateCommittedResource(&hd.Properties, flags, pDesc, state, clear, riid, ppvResource);
  }

  D3D12QueryHeap::D3D12QueryHeap(D3D12Device* device, const D3D12_QUERY_HEAP_DESC& desc)
  : D3D12Child(device), m_desc(desc) {
    VkQueryType type;
    VkQueryControlFlags flags = 0;
    switch (desc.Type) {
      case D3D12_QUERY_HEAP_TYPE_OCCLUSION: type = VK_QUERY_TYPE_OCCLUSION; flags = VK_QUERY_CONTROL_PRECISE_BIT; break;
      case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS: type = VK_QUERY_TYPE_PIPELINE_STATISTICS; break;
      default: type = VK_QUERY_TYPE_TIMESTAMP; break;
    }
    bool stats = type == VK_QUERY_TYPE_PIPELINE_STATISTICS;
    if (stats && !device->dxvk()->features().core.features.pipelineStatisticsQuery)
      throw DxvkError("D3D12: this device has no pipeline statistics");
    m_queries.resize(desc.Count);
    m_used.resize(desc.Count, false);
    for (UINT i = 0; i < desc.Count; i++)
      m_queries[i] = device->dxvk()->createGpuQuery(type, flags, 0);
  }

  HRESULT STDMETHODCALLTYPE D3D12QueryHeap::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12QueryHeap) });
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap) {
    if (!pDesc || !pDesc->Count) return E_INVALIDARG;
    if (pDesc->Type != D3D12_QUERY_HEAP_TYPE_OCCLUSION && pDesc->Type != D3D12_QUERY_HEAP_TYPE_TIMESTAMP
     && pDesc->Type != D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP && pDesc->Type != D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS)
      return notImpl("this kind of query heap");
    try {
      Com<D3D12QueryHeap> h = new D3D12QueryHeap(this, *pDesc);
      return ppvHeap ? h->QueryInterface(riid, ppvHeap) : S_FALSE;
    } catch (const DxvkError& e) {
      Logger::warn(e.message());
      return E_NOTIMPL;
    }
  }

  uint64_t D3D12Device::timestampFrequency() const {
    float period = m_dxvkAdapter->deviceProperties().limits.timestampPeriod;
    return uint64_t(1000000000.0 / (period > 0 ? period : 1.0f));
  }

  D3D12CommandSignature::D3D12CommandSignature(D3D12Device* device, const D3D12_COMMAND_SIGNATURE_DESC& desc)
  : D3D12Child(device), stride(desc.ByteStride), args(desc.pArgumentDescs, desc.pArgumentDescs + desc.NumArgumentDescs) {
    if (!args.empty())
      last = args.back().Type;
    simple = args.size() == 1;
  }

  HRESULT STDMETHODCALLTYPE D3D12CommandSignature::QueryInterface(REFIID riid, void** ppv) {
    return childQuery(riid, ppv, { __uuidof(ID3D12Pageable), __uuidof(ID3D12CommandSignature) });
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* pDesc, ID3D12RootSignature*,
      REFIID riid, void** ppv) {
    if (!pDesc || !pDesc->NumArgumentDescs || !pDesc->pArgumentDescs) return E_INVALIDARG;
    // the last argument is the draw or the dispatch; before it may come the root
    // constants, root views and vertex or index buffers that change for each one
    UINT bytes = 0;
    for (UINT i = 0; i < pDesc->NumArgumentDescs; i++) {
      const D3D12_INDIRECT_ARGUMENT_DESC& a = pDesc->pArgumentDescs[i];
      bool isLast = i + 1 == pDesc->NumArgumentDescs;
      switch (a.Type) {
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:           if (!isLast) return E_INVALIDARG; bytes += 16; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:   if (!isLast) return E_INVALIDARG; bytes += 20; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:       if (!isLast) return E_INVALIDARG; bytes += 12; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: bytes += 16; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:  bytes += 16; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:           bytes += 4 * a.Constant.Num32BitValuesToSet; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
        case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
        case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: bytes += 8; break;
        default: return notImpl("this indirect argument (mesh shaders or rays)");
      }
    }
    if (pDesc->ByteStride < bytes) return E_INVALIDARG;
    Com<D3D12CommandSignature> c = new D3D12CommandSignature(this, *pDesc);
    return ppv ? c->QueryInterface(riid, ppv) : S_FALSE;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::SetEventOnMultipleFenceCompletion(ID3D12Fence* const* ppFences, const UINT64* values, UINT n,
      D3D12_MULTIPLE_FENCE_WAIT_FLAGS flags, HANDLE hEvent) {
    if (!n) { if (hEvent) SetEvent(hEvent); return S_OK; }
    if (!ppFences || !values) return E_INVALIDARG;
    bool any = flags & D3D12_MULTIPLE_FENCE_WAIT_FLAG_ANY;
    if (!hEvent) {
      // wait here: for one of them, or for all
      for (;;) {
        UINT done = 0;
        for (UINT i = 0; i < n; i++) if (ppFences[i]->GetCompletedValue() >= values[i]) done++;
        if (any ? done > 0 : done == n) return S_OK;
        if (!any) {
          for (UINT i = 0; i < n; i++) static_cast<D3D12Fence*>(ppFences[i])->signal()->wait(values[i]);
          return S_OK;
        }
        Sleep(1);
      }
    }
    // with an event: it is set once the condition holds
    struct Counter { std::atomic<UINT> left; std::atomic<bool> set; HANDLE ev; bool any; };
    auto c = std::make_shared<Counter>();
    c->left = n; c->set = false; c->ev = hEvent; c->any = any;
    for (UINT i = 0; i < n; i++) {
      static_cast<D3D12Fence*>(ppFences[i])->signal()->setCallback(values[i], [c] () {
        if (c->any) { if (!c->set.exchange(true)) SetEvent(c->ev); return; }
        if (--c->left == 0) SetEvent(c->ev);
      });
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::EnqueueMakeResident(D3D12_RESIDENCY_FLAGS, UINT, ID3D12Pageable* const*, ID3D12Fence* pFence, UINT64 value) {
    // everything is always resident here
    if (pFence) pFence->Signal(value);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D12Device::CreateCommandList1(UINT, D3D12_COMMAND_LIST_TYPE type, D3D12_COMMAND_LIST_FLAGS, REFIID riid, void** pp) {
    // a command list made closed: Reset opens it
    Com<D3D12CommandList> l = new D3D12CommandList(this, type, nullptr);
    l->Close();
    return pp ? l->QueryInterface(riid, pp) : S_FALSE;
  }

  D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE D3D12Device::GetResourceAllocationInfo1(D3D12_RESOURCE_ALLOCATION_INFO* ret,
      UINT mask, UINT num, const D3D12_RESOURCE_DESC* descs, D3D12_RESOURCE_ALLOCATION_INFO1* info1) {
    GetResourceAllocationInfo(ret, mask, num, descs);
    if (info1) {
      UINT64 at = 0;
      for (UINT i = 0; i < num; i++) {
        D3D12_RESOURCE_ALLOCATION_INFO one;
        GetResourceAllocationInfo(&one, mask, 1, &descs[i]);
        at = align(at, one.Alignment);
        info1[i].Offset = at;
        info1[i].Alignment = one.Alignment;
        info1[i].SizeInBytes = one.SizeInBytes;
        at += one.SizeInBytes;
      }
    }
    return ret;
  }

  // ---------------------------------------------------------------- pipeline state streams (ID3D12Device2)
  // Each subobject starts at a pointer-aligned place with its type; its desc
  // follows at the desc's own alignment (as d3dx12's CD3DX12_PIPELINE_STATE_STREAM_* lay it out).
  HRESULT STDMETHODCALLTYPE D3D12Device::CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, REFIID riid, void** pp) {
    if (!pDesc || !pDesc->pPipelineStateSubobjectStream) return E_INVALIDARG;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g = { };
    D3D12_COMPUTE_PIPELINE_STATE_DESC c = { };
    // the defaults a stream leaves out
    g.SampleMask = UINT_MAX;
    g.SampleDesc.Count = 1;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    g.RasterizerState.DepthClipEnable = TRUE;
    g.DepthStencilState.DepthEnable = TRUE;
    g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    g.DepthStencilState.StencilReadMask = g.DepthStencilState.StencilWriteMask = 0xff;
    D3D12_DEPTH_STENCILOP_DESC op = { D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS };
    g.DepthStencilState.FrontFace = g.DepthStencilState.BackFace = op;
    for (auto& t : g.BlendState.RenderTarget) {
      t.SrcBlend = t.SrcBlendAlpha = D3D12_BLEND_ONE;
      t.DestBlend = t.DestBlendAlpha = D3D12_BLEND_ZERO;
      t.BlendOp = t.BlendOpAlpha = D3D12_BLEND_OP_ADD;
      t.LogicOp = D3D12_LOGIC_OP_NOOP;
      t.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    bool hasCs = false, hasGfx = false;
    const uint8_t* p = static_cast<const uint8_t*>(pDesc->pPipelineStateSubobjectStream);
    const uint8_t* end = p + pDesc->SizeInBytes;
    auto take = [&] (size_t al, size_t sz) -> const void* {
      size_t at = align(sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE), al);
      if (p + at + sz > end) return nullptr;
      const void* d = p + at;
      p += align(at + sz, sizeof(void*));
      return d;
    };
#define PX_TAKE(T) static_cast<const T*>(take(alignof(T), sizeof(T)))
    while (p + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) <= end) {
      auto type = *reinterpret_cast<const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(p);
      const void* d = nullptr;
      switch (type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: {
          using RootSigPtr = ID3D12RootSignature*;
          auto* v = PX_TAKE(RootSigPtr); if (!v) return E_INVALIDARG;
          g.pRootSignature = c.pRootSignature = *v; d = v; break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; g.VS = *v; hasGfx = true; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; g.PS = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; g.DS = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; g.HS = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; g.GS = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS: { auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG; c.CS = *v; hasCs = true; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: {
          auto* v = PX_TAKE(D3D12_SHADER_BYTECODE); if (!v) return E_INVALIDARG;
          if (v->BytecodeLength) return notImpl("mesh shaders");
          d = v; break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: { auto* v = PX_TAKE(D3D12_STREAM_OUTPUT_DESC); if (!v) return E_INVALIDARG; g.StreamOutput = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: { auto* v = PX_TAKE(D3D12_BLEND_DESC); if (!v) return E_INVALIDARG; g.BlendState = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: { auto* v = PX_TAKE(UINT); if (!v) return E_INVALIDARG; g.SampleMask = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: { auto* v = PX_TAKE(D3D12_RASTERIZER_DESC); if (!v) return E_INVALIDARG; g.RasterizerState = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: { auto* v = PX_TAKE(D3D12_DEPTH_STENCIL_DESC); if (!v) return E_INVALIDARG; g.DepthStencilState = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: { auto* v = PX_TAKE(D3D12_INPUT_LAYOUT_DESC); if (!v) return E_INVALIDARG; g.InputLayout = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: { auto* v = PX_TAKE(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE); if (!v) return E_INVALIDARG; g.IBStripCutValue = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: { auto* v = PX_TAKE(D3D12_PRIMITIVE_TOPOLOGY_TYPE); if (!v) return E_INVALIDARG; g.PrimitiveTopologyType = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: {
          auto* v = PX_TAKE(D3D12_RT_FORMAT_ARRAY); if (!v) return E_INVALIDARG;
          g.NumRenderTargets = std::min<UINT>(v->NumRenderTargets, 8);
          for (UINT i = 0; i < 8; i++) g.RTVFormats[i] = v->RTFormats[i];
          d = v; break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: { auto* v = PX_TAKE(DXGI_FORMAT); if (!v) return E_INVALIDARG; g.DSVFormat = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: { auto* v = PX_TAKE(DXGI_SAMPLE_DESC); if (!v) return E_INVALIDARG; g.SampleDesc = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: { auto* v = PX_TAKE(UINT); if (!v) return E_INVALIDARG; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: { auto* v = PX_TAKE(D3D12_CACHED_PIPELINE_STATE); if (!v) return E_INVALIDARG; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: { auto* v = PX_TAKE(D3D12_PIPELINE_STATE_FLAGS); if (!v) return E_INVALIDARG; g.Flags = c.Flags = *v; d = v; break; }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: {
          auto* v = PX_TAKE(D3D12_DEPTH_STENCIL_DESC1); if (!v) return E_INVALIDARG;
          g.DepthStencilState.DepthEnable = v->DepthEnable;
          g.DepthStencilState.DepthWriteMask = v->DepthWriteMask;
          g.DepthStencilState.DepthFunc = v->DepthFunc;
          g.DepthStencilState.StencilEnable = v->StencilEnable;
          g.DepthStencilState.StencilReadMask = v->StencilReadMask;
          g.DepthStencilState.StencilWriteMask = v->StencilWriteMask;
          g.DepthStencilState.FrontFace = v->FrontFace;
          g.DepthStencilState.BackFace = v->BackFace;
          d = v; break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: {
          auto* v = PX_TAKE(D3D12_VIEW_INSTANCING_DESC); if (!v) return E_INVALIDARG;
          if (v->ViewInstanceCount > 1) return notImpl("view instancing");
          d = v; break;
        }
        default:
          Logger::warn(str::format("D3D12: pipeline state stream: subobject ", uint32_t(type), " is not known here"));
          return E_INVALIDARG;
      }
      if (!d) return E_INVALIDARG;
    }
#undef PX_TAKE
    if (hasCs && !hasGfx) return CreateComputePipelineState(&c, riid, pp);
    return CreateGraphicsPipelineState(&g, riid, pp);
  }

}
