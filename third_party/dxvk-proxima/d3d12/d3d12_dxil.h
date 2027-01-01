// Proxima's Direct3D 12: Shader Model 6 (DXIL) shaders through dxil-spirv (MIT).
// Written for Proxima.
#pragma once

#include "../dxvk/dxvk_shader.h"

#include <string>
#include <vector>

namespace dxvk {

  struct D3D12DxilSemantic {
    std::string name;
    unsigned    index;
    unsigned    location;
  };

  // How a shader meets its neighbours: the input layout for a vertex shader,
  // the previous stage's outputs for a pixel shader, and where to put its own.
  struct D3D12DxilLink {
    const std::vector<D3D12DxilSemantic>* vertexInputs = nullptr;
    const std::vector<D3D12DxilSemantic>* previousOutputs = nullptr;
    std::vector<D3D12DxilSemantic>*       outputs = nullptr;
    uint32_t                              renderTargetMask = 0xFF;
    bool                                  demoteToHelper = false;
  };

  bool D3D12IsDxil(const void* code, size_t size);
  Rc<DxvkShader> D3D12CompileDxil(const void* code, size_t size, const D3D12DxilLink& link);

}
