# Proxima OS port of mlibc (Rabbit Hop stage 10)
sysdep_supported_options = {
	'posix': true,
	'glibc': true,
}

rtld_sources += files('sysdeps.cpp')
rtld_include_dirs += include_directories('include')

libc_sources += files('entry.cpp', 'sysdeps.cpp', 'thread.cpp')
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
