soft2d_src = [
    'soft2d.c',
    'soft2d_access.c',
    'soft2d_gc.c',
    'soft2d_sync.c',
    'soft2d_module.c',
]

soft2d_lib = shared_module(
    'soft2d',
    soft2d_src,
    include_directories: [inc, xorg_inc],
    c_args: xorg_c_args,
    dependencies: [
        common_dep,
        dependency('libdrm', version: '>= 2.4.46'),
        gbm_dep,
    ],
    install: true,
    install_dir: module_dir,
)

if get_option('tests') and host_machine.system() == 'linux' and cc.has_link_argument('-Wl,-wrap=poll')
    soft2d_access_test = executable(
        'soft2d-access-test',
        ['soft2d-access-test.c', 'soft2d_access.c'],
        include_directories: [inc, xorg_inc],
        c_args: xorg_c_args,
        link_args: ['-Wl,-wrap=poll', '-Wl,-wrap=ioctl'],
        dependencies: [common_dep, libdrm_dep, gbm_dep],
    )
    test('soft2d DMA-BUF CPU access', soft2d_access_test)
endif
