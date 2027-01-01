// Proxima's Direct3D 12: Shader Model 6 (DXIL) shaders, turned into SPIR-V by dxil-spirv
// (Hans-Kristian Arntzen, MIT licence) and handed to DXVK like its own DXBC shaders.
// Every resource lands on the same DXVK binding slot a DXBC shader would use for that
// register, so the root signature code binds both kinds the same way.
// Written for Proxima.
#include "d3d12_dxil.h"

#include "../dxbc/dxbc_util.h"
#include "../spirv/spirv_code_buffer.h"
#include "../util/sha1/sha1_util.h"

#include <dxil_spirv_c.h>

#include <cctype>
#include <cstring>

namespace dxvk {

  static const uint32_t FourCC_DXBC = 0x43425844;   // 'DXBC'
  static const uint32_t FourCC_DXIL = 0x4C495844;   // 'DXIL'

  bool D3D12IsDxil(const void* code, size_t size) {
    const uint8_t* b = static_cast<const uint8_t*>(code);
    auto rd = [&] (size_t off) { uint32_t v = 0; if (off + 4 <= size) std::memcpy(&v, b + off, 4); return v; };
    if (size < 32 || rd(0) != FourCC_DXBC)
      return false;
    uint32_t parts = rd(28);
    for (uint32_t i = 0; i < parts && 32 + 4 * i + 4 <= size; i++) {
      if (rd(rd(32 + 4 * i)) == FourCC_DXIL)
        return true;
    }
    return false;
  }

  static bool SameSemantic(const char* a, const std::string& b) {
    size_t n = std::strlen(a);
    if (n != b.size()) return false;
    for (size_t i = 0; i < n; i++)
      if (std::toupper(uint8_t(a[i])) != std::toupper(uint8_t(b[i]))) return false;
    return true;
  }

  namespace {
    struct Remap {
      DxbcProgramType stage;
      std::vector<DxvkResourceSlot> slots;
      const std::vector<D3D12DxilSemantic>* vertexInputs = nullptr;   // input layout, in order
      const std::vector<D3D12DxilSemantic>* linkInputs = nullptr;     // previous stage's outputs
      std::vector<D3D12DxilSemantic>* linkOutputs = nullptr;
      uint32_t inputMask = 0, outputMask = 0;
      bool failed = false;
      std::string error;

      void slot(uint32_t binding, VkDescriptorType type, VkImageViewType view, VkAccessFlags access) {
        for (const auto& s : slots) if (s.slot == binding) return;
        slots.push_back({ binding, type, view, access });
      }
    };

    VkImageViewType ViewType(dxil_spv_resource_kind k) {
      switch (k) {
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D:          return VK_IMAGE_VIEW_TYPE_1D;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY:    return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D:
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS:        return VK_IMAGE_VIEW_TYPE_2D;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_3D:          return VK_IMAGE_VIEW_TYPE_3D;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE:        return VK_IMAGE_VIEW_TYPE_CUBE;
        case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:  return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        default:                                         return VK_IMAGE_VIEW_TYPE_MAX_ENUM;
      }
    }

    bool IsBuffer(dxil_spv_resource_kind k) {
      return k == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER || k == DXIL_SPV_RESOURCE_KIND_RAW_BUFFER
          || k == DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER;
    }

    bool CheckRange(Remap* r, const dxil_spv_d3d_binding* b) {
      if (b->register_space != 0 || b->range_size != 1) {
        r->failed = true;
        r->error = str::format("register space ", b->register_space, " or array of ", b->range_size, " is not supported yet");
        return false;
      }
      return true;
    }

    dxil_spv_bool SrvRemap(void* user, const dxil_spv_d3d_binding* b, dxil_spv_srv_vulkan_binding* v) {
      auto* r = static_cast<Remap*>(user);
      if (!CheckRange(r, b) || b->register_index >= DxbcResourceBindingCount) return DXIL_SPV_FALSE;
      std::memset(v, 0, sizeof(*v));
      uint32_t slot = computeSrvBinding(r->stage, b->register_index);
      v->buffer_binding.set = 0;
      v->buffer_binding.binding = slot;
      if (IsBuffer(b->kind)) {
        v->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER;
        r->slot(slot, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_IMAGE_VIEW_TYPE_MAX_ENUM, VK_ACCESS_SHADER_READ_BIT);
      } else {
        v->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        r->slot(slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ViewType(b->kind), VK_ACCESS_SHADER_READ_BIT);
      }
      return DXIL_SPV_TRUE;
    }

    dxil_spv_bool UavRemap(void* user, const dxil_spv_uav_d3d_binding* u, dxil_spv_uav_vulkan_binding* v) {
      auto* r = static_cast<Remap*>(user);
      const dxil_spv_d3d_binding* b = &u->d3d_binding;
      if (!CheckRange(r, b) || b->register_index >= DxbcUavBindingCount) return DXIL_SPV_FALSE;
      if (u->has_counter) {
        r->failed = true;
        r->error = "UAV counters are not supported yet";
        return DXIL_SPV_FALSE;
      }
      std::memset(v, 0, sizeof(*v));
      uint32_t slot = computeUavBinding(r->stage, b->register_index);
      v->buffer_binding.set = 0;
      v->buffer_binding.binding = slot;
      VkAccessFlags rw = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      if (IsBuffer(b->kind)) {
        v->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER;
        r->slot(slot, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_IMAGE_VIEW_TYPE_MAX_ENUM, rw);
      } else {
        v->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        r->slot(slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, ViewType(b->kind), rw);
      }
      return DXIL_SPV_TRUE;
    }

    dxil_spv_bool CbvRemap(void* user, const dxil_spv_d3d_binding* b, dxil_spv_cbv_vulkan_binding* v) {
      auto* r = static_cast<Remap*>(user);
      if (!CheckRange(r, b) || b->register_index >= DxbcConstBufBindingCount) return DXIL_SPV_FALSE;
      std::memset(v, 0, sizeof(*v));
      uint32_t slot = computeConstantBufferBinding(r->stage, b->register_index);
      v->push_constant = DXIL_SPV_FALSE;
      v->vulkan.uniform_binding.set = 0;
      v->vulkan.uniform_binding.binding = slot;
      v->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
      r->slot(slot, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_IMAGE_VIEW_TYPE_MAX_ENUM, VK_ACCESS_UNIFORM_READ_BIT);
      return DXIL_SPV_TRUE;
    }

    dxil_spv_bool SamplerRemap(void* user, const dxil_spv_d3d_binding* b, dxil_spv_vulkan_binding* v) {
      auto* r = static_cast<Remap*>(user);
      if (!CheckRange(r, b) || b->register_index >= DxbcSamplerBindingCount) return DXIL_SPV_FALSE;
      std::memset(v, 0, sizeof(*v));
      uint32_t slot = computeSamplerBinding(r->stage, b->register_index);
      v->set = 0;
      v->binding = slot;
      r->slot(slot, VK_DESCRIPTOR_TYPE_SAMPLER, VK_IMAGE_VIEW_TYPE_MAX_ENUM, 0);
      return DXIL_SPV_TRUE;
    }

    // Vertex inputs take the position of their element in the input layout.
    dxil_spv_bool VertexInputRemap(void* user, const dxil_spv_d3d_vertex_input* in, dxil_spv_vulkan_vertex_input* out) {
      auto* r = static_cast<Remap*>(user);
      out->location = in->start_row;
      if (r->vertexInputs) {
        for (const auto& s : *r->vertexInputs) {
          if (SameSemantic(in->semantic, s.name) && in->semantic_index == s.index) {
            out->location = s.location;
            break;
          }
        }
      }
      r->inputMask |= 1u << (out->location & 31);
      return DXIL_SPV_TRUE;
    }

    // Outputs keep their row; the next stage finds them by semantic.
    dxil_spv_bool OutputRemap(void* user, const dxil_spv_d3d_shader_stage_io* io, dxil_spv_vulkan_shader_stage_io* v) {
      auto* r = static_cast<Remap*>(user);
      v->location = io->start_row;
      v->component = 0;
      v->flags = 0;
      if (r->linkOutputs)
        r->linkOutputs->push_back({ io->semantic, io->semantic_index, io->start_row });
      r->outputMask |= 1u << (io->start_row & 31);
      return DXIL_SPV_TRUE;
    }

    dxil_spv_bool InputRemap(void* user, const dxil_spv_d3d_shader_stage_io* io, dxil_spv_vulkan_shader_stage_io* v) {
      auto* r = static_cast<Remap*>(user);
      v->location = io->start_row;
      v->component = 0;
      v->flags = 0;
      if (r->linkInputs) {
        for (const auto& s : *r->linkInputs) {
          if (SameSemantic(io->semantic, s.name) && io->semantic_index == s.index) {
            v->location = s.location;
            break;
          }
        }
      }
      r->inputMask |= 1u << (v->location & 31);
      return DXIL_SPV_TRUE;
    }

    void LogCallback(void*, dxil_spv_log_level level, const char* msg) {
      if (level == DXIL_SPV_LOG_LEVEL_ERROR)
        Logger::err(str::format("dxil-spirv: ", msg));
      else if (level == DXIL_SPV_LOG_LEVEL_WARN)
        Logger::warn(str::format("dxil-spirv: ", msg));
    }
  }

  Rc<DxvkShader> D3D12CompileDxil(const void* code, size_t size, const D3D12DxilLink& link) {
    dxil_spv_set_thread_log_callback(LogCallback, nullptr);
    dxil_spv_begin_thread_allocator_context();
    Rc<DxvkShader> shader;
    dxil_spv_parsed_blob blob = nullptr;
    dxil_spv_converter conv = nullptr;
    std::string error;

    do {
      if (dxil_spv_parse_dxil_blob(code, size, &blob) != DXIL_SPV_SUCCESS) { error = "cannot parse"; break; }
      dxil_spv_shader_stage st = dxil_spv_parsed_blob_get_shader_stage(blob);
      Remap r;
      VkShaderStageFlagBits vkStage;
      switch (st) {
        case DXIL_SPV_STAGE_VERTEX:  r.stage = DxbcProgramType::VertexShader;  vkStage = VK_SHADER_STAGE_VERTEX_BIT; break;
        case DXIL_SPV_STAGE_PIXEL:   r.stage = DxbcProgramType::PixelShader;   vkStage = VK_SHADER_STAGE_FRAGMENT_BIT; break;
        case DXIL_SPV_STAGE_COMPUTE: r.stage = DxbcProgramType::ComputeShader; vkStage = VK_SHADER_STAGE_COMPUTE_BIT; break;
        default: error = str::format("shader stage ", uint32_t(st), " is not supported by this Vulkan yet"); break;
      }
      if (!error.empty()) break;
      r.vertexInputs = link.vertexInputs;
      r.linkInputs = link.previousOutputs;
      r.linkOutputs = link.outputs;

      if (dxil_spv_create_converter(blob, &conv) != DXIL_SPV_SUCCESS) { error = "cannot start the converter"; break; }
      dxil_spv_converter_set_srv_remapper(conv, SrvRemap, &r);
      dxil_spv_converter_set_uav_remapper(conv, UavRemap, &r);
      dxil_spv_converter_set_cbv_remapper(conv, CbvRemap, &r);
      dxil_spv_converter_set_sampler_remapper(conv, SamplerRemap, &r);
      dxil_spv_converter_set_vertex_input_remapper(conv, VertexInputRemap, &r);
      dxil_spv_converter_set_stage_output_remapper(conv, OutputRemap, &r);
      dxil_spv_converter_set_stage_input_remapper(conv, InputRemap, &r);
      if (link.demoteToHelper) {
        dxil_spv_option_shader_demote_to_helper demote = { { DXIL_SPV_OPTION_SHADER_DEMOTE_TO_HELPER }, DXIL_SPV_TRUE };
        dxil_spv_converter_add_option(conv, &demote.base);
      }

      if (dxil_spv_converter_run(conv) != DXIL_SPV_SUCCESS || r.failed) {
        error = r.failed ? r.error : "conversion failed";
        break;
      }
      dxil_spv_compiled_spirv spv = { };
      if (dxil_spv_converter_get_compiled_spirv(conv, &spv) != DXIL_SPV_SUCCESS || !spv.size) { error = "no SPIR-V"; break; }

      DxvkShaderCreateInfo info;
      info.stage = vkStage;
      info.resourceSlotCount = uint32_t(r.slots.size());
      info.resourceSlots = r.slots.data();
      info.inputMask = r.inputMask;
      info.outputMask = r.outputMask;
      if (vkStage == VK_SHADER_STAGE_FRAGMENT_BIT)
        info.outputMask = link.renderTargetMask;
      SpirvCodeBuffer buf(uint32_t(spv.size / 4), static_cast<const uint32_t*>(spv.data));
      shader = new DxvkShader(info, std::move(buf));
      Sha1Hash hash = Sha1Hash::compute(code, size);
      DxvkShaderKey key(vkStage, hash);
      shader->setShaderKey(key);
    } while (false);

    if (conv) dxil_spv_converter_free(conv);
    if (blob) dxil_spv_parsed_blob_free(blob);
    dxil_spv_end_thread_allocator_context();
    if (shader == nullptr)
      Logger::err(str::format("D3D12: DXIL shader: ", error));
    return shader;
  }

}
