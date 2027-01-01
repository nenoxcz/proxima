// Proxima: dxil-spirv can also read DXBC through dxbc-spirv. Proxima's Direct3D 12
// gives DXBC shaders to DXVK instead, so that path is left out and this stands in
// for its entry points. Written for Proxima.
#include "module.hpp"

namespace LLVMBC {
Module *parseDXBCIR(LLVMContext &, dxbc_spv::ir::Builder &) { return nullptr; }
Module *parseDXBCBinary(LLVMContext &, const void *, size_t) { return nullptr; }
}
