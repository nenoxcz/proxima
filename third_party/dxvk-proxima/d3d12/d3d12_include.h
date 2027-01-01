// Proxima's Direct3D 12 (stage 77): our own front end on DXVK's Vulkan back end.
// Written for Proxima; uses DXVK's back end and DXGI code (zlib licence) and Microsoft's
// DirectX-Headers (MIT) for the D3D12 declarations.
#pragma once

#include "../dxgi/dxgi_include.h"
#include <directx/d3d12.h>
#include <dxguids/dxguids.h>
#include <dxgi1_6.h>

#include "../dxvk/dxvk_device.h"
#include "../dxvk/dxvk_context.h"
#include "../dxbc/dxbc_module.h"
#include "../util/com/com_object.h"
#include "../util/com/com_pointer.h"
#include "../util/log/log.h"
#include "../util/util_string.h"
