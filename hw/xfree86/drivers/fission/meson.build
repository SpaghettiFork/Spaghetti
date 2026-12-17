fission_srcs = [
    'dri2.c',
    'driver.c',
    'drmmode_display.c',
    'dumb_bo.c',
    'pageflip.c',
    'present.c',
    'vblank.c',
]

fission_drv_lib = shared_module(
    'fission_drv',
    fission_srcs,
    name_prefix: '',

    include_directories: [inc, xorg_inc],
    c_args: xorg_c_args,
    dependencies: [
        common_dep,
        udev_dep,
        libdrm_dep,
        gbm_dep,
    ],

	name_suffix: module_suffix,
    install: true,
    install_dir: join_paths(module_dir, 'drivers'),
)

# Test that we don't have any unresolved symbols from our module to Xorg.
xorg_build_root = join_paths(meson.project_build_root(), 'hw', 'xfree86')
symbol_test_args = []
symbol_test_args += xorgserver_lib.full_path()
symbol_test_args += shadow_lib.full_path()
if build_glx
    symbol_test_args += glx_lib.full_path()
endif
if build_glamor
    symbol_test_args += glamoregl_lib.full_path()
endif
if build_soft2d
    symbol_test_args += soft2d_lib.full_path()
endif
symbol_test_args += fission_drv_lib.full_path()

install_man(configure_file(
    input: 'fission.man',
    output: 'fission.4',
    configuration: manpage_config,
))

test('fission symbol test',
    xorg_symbol_test,
    args: symbol_test_args,
)
fission_prime_test = executable(
    'fission-prime-handles-test',
    ['dumb-bo-test.c', 'dumb_bo.c'],
    include_directories: inc,
    dependencies: [common_dep, libdrm_dep],
)

test('fission PRIME handles', fission_prime_test)

fission_scanout_test = executable(
    'fission-scanout-target-test',
    ['scanout-target-test.c'],
    include_directories: [inc, xorg_inc],
    dependencies: [common_dep],
    link_args: ['-Wl,--wrap=DamageDestroy', '-Wl,--wrap=DamageRegister'],
)

test('fission scanout target', fission_scanout_test)

fission_vblank_test = executable(
    'fission-vblank-queue-test',
    ['vblank-queue-test.c'],
    include_directories: [inc, xorg_inc],
    dependencies: [common_dep, libdrm_dep],
)

test('fission vblank queue', fission_vblank_test)

fission_shadow_test = executable(
    'fission-shadow-create-test',
    ['shadow-create-test.c'],
    include_directories: [inc, xorg_inc],
    dependencies: [common_dep],
)

test('fission shadow create', fission_shadow_test)
