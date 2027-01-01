#!/usr/bin/env python3
# Proxima's changes to DXVK 1.10.3 (zlib licence: altered source, marked as such).
# Proxima's Vulkan is SwiftShader on the CPU, which has no geometry or tessellation
# shaders, no transform feedback, one viewport, no dual-source blending, no logic ops
# and no gather with arbitrary offsets. DXVK asks for all of them up front and gives
# up without them; here it takes each one the device has, and a program that creates
# a geometry, hull or domain shader without it gets an error instead of a device that
# would fail later. Each edit is made once.
import sys
src = sys.argv[1]
MARK = "// proxima: optional on CPU Vulkan"

def edit(path, pairs):
    p = src + "/" + path
    t = open(p).read()
    for old, new in pairs:
        if new in t:
            continue
        if old not in t:
            sys.exit("patch.py: not found in %s: %s" % (path, old.strip()))
        t = t.replace(old, new, 1)
    open(p, "w").write(t)

def opt(field, ext="core.features"):
    return ("enabled.%s.%s" % (ext, field), "supported.%s.%s;  %s" % (ext, field, MARK))

d3d11 = []
for f, ext, pad in [("geometryShader", "core.features", 26), ("multiViewport", "core.features", 25),
                    ("shaderImageGatherExtended", "core.features", 13), ("dualSrcBlend", "core.features", 26),
                    ("tessellationShader", "core.features", 20), ("transformFeedback", "extTransformFeedback", 14),
                    ("geometryStreams", "extTransformFeedback", 16)]:
    lhs = "enabled.%s.%s" % (ext, f)
    d3d11.append((lhs + " " * pad + "= VK_TRUE;", lhs + " " * pad + "= supported.%s.%s;  %s" % (ext, f, MARK)))
# logicOp for feature level 11.1 (10.0 already takes what the device has)
d3d11.append(("      enabled.core.features.logicOp                               = VK_TRUE;",
              "      enabled.core.features.logicOp                               = supported.core.features.logicOp;  " + MARK))

edit("src/d3d11/d3d11_device.cpp", d3d11)
edit("src/d3d9/d3d9_device.cpp", [
    ("enabled.core.features.geometryShader = VK_TRUE;", "enabled.core.features.geometryShader = supported.core.features.geometryShader;  " + MARK),
    ("enabled.core.features.multiViewport = VK_TRUE;", "enabled.core.features.multiViewport = supported.core.features.multiViewport;  " + MARK),
])

# say why Vulkan refused the device (DXVK 1.10 drops the code)
edit("src/dxvk/dxvk_adapter.cpp", [(
    """    if (vr != VK_SUCCESS)
      throw DxvkError("DxvkAdapter: Failed to create device");""",
    """    if (vr != VK_SUCCESS) {
      Logger::err(str::format("DxvkAdapter: vkCreateDevice failed: ", vr));  // proxima: say why
      throw DxvkError("DxvkAdapter: Failed to create device");
    }""")])

# geometry, hull and domain shaders: an error where the device has none
p = src + "/src/d3d11/d3d11_device.cpp"
t = open(p).read()
for fn, out, feat, what in [
    ("CreateGeometryShader(", "ppGeometryShader", "geometryShader", "geometry shaders"),
    ("CreateGeometryShaderWithStreamOutput(", "ppGeometryShader", "geometryShader", "geometry shaders"),
    ("CreateHullShader(", "ppHullShader", "tessellationShader", "tessellation"),
    ("CreateDomainShader(", "ppDomainShader", "tessellationShader", "tessellation")]:
    head = "HRESULT STDMETHODCALLTYPE D3D11Device::" + fn
    i = t.index(head)
    j = t.index("InitReturnPtr(%s);" % out, i) + len("InitReturnPtr(%s);" % out)
    g = ("\n    if (!m_dxvkDevice->features().core.features.%s) {  %s\n"
         "      Logger::err(\"D3D11: this Vulkan device has no %s\");\n"
         "      return E_INVALIDARG;\n    }") % (feat, MARK, what)
    if t[j:j + len(g)] != g:
        t = t[:j] + g + t[j:]
open(p, "w").write(t)

# each library at its own base below 4 GB, after vulkan-1.dll's (0xC2000000), stripped
for path, name, base in [("src/dxgi/meson.build", "dxgi_dll", "0xC2800000"),
                         ("src/d3d11/meson.build", "d3d11_dll", "0xC3000000"),
                         ("src/d3d9/meson.build", "d3d9_dll", "0xC3800000"),
                         ("src/d3d10/meson.build", "d3d10_core_dll", "0xC4000000")]:
    p = src + "/" + path
    t = open(p).read()
    i = t.index(name + " = shared_library(")
    j = t.index("name_prefix         : '',", i) + len("name_prefix         : '',")
    line = "\n  link_args           : [ '-s', '-Wl,--image-base,%s' ],  # proxima" % base
    if t[j:j + len(line)] != line:
        t = t[:j] + line + t[j:]
    open(p, "w").write(t)

# Stage 77: Proxima's own Direct3D 12 (third_party/dxvk-proxima/d3d12, written for Proxima)
# is built inside this tree so it can use DXVK's back end, DXBC compiler and DXGI swap chain.
# The D3D12 declarations come from Microsoft's DirectX-Headers (MIT), passed as argv[2];
# argv[3] and argv[4] are dxil-spirv's source folder and the library its build.sh made.
if len(sys.argv) > 4:
    import os, shutil
    here = os.path.dirname(os.path.abspath(__file__))
    dst = src + "/src/d3d12"
    os.makedirs(dst, exist_ok=True)
    for name in sorted(os.listdir(here + "/d3d12")):
        shutil.copyfile(here + "/d3d12/" + name, dst + "/" + name)
    mb = open(dst + "/meson.build").read()
    mb = ("proxima_dx_headers = '%s'\nproxima_dxil_src = '%s'\nproxima_dxil_lib = '%s'\n"
          % (os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3]), os.path.abspath(sys.argv[4]))) + mb
    open(dst + "/meson.build", "w").write(mb)
    edit("src/meson.build", [(
        "if get_option('enable_d3d10')\n",
        "if get_option('enable_d3d11')\n  subdir('d3d12')  # proxima: stage 77\nendif\n\nif get_option('enable_d3d10')\n")])
