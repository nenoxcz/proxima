# Proxima OS port of mlibc (Rabbit Hop stage 10)
sysdep_supported_options = {
	'posix': true,
	'glibc': true,
}

rtld_sources += files('sysdeps.cpp', 'string-x86_64.c')
rtld_include_dirs += include_directories('include')

libc_sources += files('entry.cpp', 'sysdeps.cpp', 'thread.cpp', 'string-x86_64.c', 'malloc.cpp')

# SSE2 memcpy, memset, strlen and friends (string-x86_64.c) stand in for
# mlibc's generic ones, which patch 0003 leaves out under this define
# (mlibc_c_args reaches every C++ file of both rtld and libc)
mlibc_c_args += ['-DMLIBC_PROXIMA_STRING=1']

# A per-thread cache in front of mlibc's malloc and free (malloc.cpp);
# patch 0004 leaves mlibc's own two out under this define
mlibc_c_args += ['-DMLIBC_PROXIMA_MALLOC=1']

# fgetc and fgetc_unlocked take a byte straight from the read buffer (patch 0005)
mlibc_c_args += ['-DMLIBC_PROXIMA_STDIO=1']
libc_include_dirs += include_directories('include')

if not no_headers
	# build.sh links every Linux ABI header into include/abi-bits and lists them
	install_headers(
		import('fs').read('abi-bits.list').strip().split('\n'),
		subdir: 'abi-bits',
		follow_symlinks: true
	)
endif

if not headers_only
	foreach crt : ['crt1', 'crti', 'crtn']
		custom_target(crt,
			build_by_default: true,
			command: c_compiler.cmd_array() + freestanding_hdrs_args + ['-c', '-o', '@OUTPUT@', '@INPUT@'],
			input: 'crt-x86_64' / crt + '.S',
			output: crt + '.o',
			install: true,
			install_dir: get_option('libdir')
		)
	endforeach
endif
