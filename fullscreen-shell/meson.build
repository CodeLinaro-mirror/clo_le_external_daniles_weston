if get_option('shell_fullscreen')
	files_shell_fullscreen = [
		'fullscreen-shell.c',
		'../shared/matrix.c',
		gen_fullscreen_shell_server,
		gen_fullscreen_shell_impl,
	]

	shared_library('fullscreen-shell',
		files_shell_fullscreen,
		include_directories:
			include_directories('..', '../libweston', '../shared'),
		dependencies: dep_libweston,
		name_prefix: '',
		install: true,
		install_dir: dir_weston_module,
	)
endif
