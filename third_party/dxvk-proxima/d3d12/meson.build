# Proxima's Direct3D 12 (stage 77), built inside DXVK's tree by build.sh.
d3d12_src = [
  '../dxgi/dxgi_format.cpp',
  '../dxgi/dxgi_monitor.cpp',
  '../dxgi/dxgi_swapchain.cpp',
  '../d3d11/d3d11_options.cpp',
  'd3d12_device.cpp',
  'd3d12_cmd.cpp',
  'd3d12_swapchain.cpp',
  'd3d12_dxil.cpp',
  'd3d12_main.cpp',
]

d3d12_dll = shared_library('d3d12'+dll_ext, d3d12_src,
  name_prefix         : '',
  cpp_args            : [ '-I' + proxima_dx_headers, '-I' + proxima_dxil_src ],
  link_args           : [ '-s', '-Wl,--image-base,0xC4400000', proxima_dxil_lib ],
  dependencies        : [ lib_dxgi, dxbc_dep, dxvk_dep ],
  include_directories : dxvk_include_path,
  install             : true,
  vs_module_defs      : 'd3d12.def',
)
