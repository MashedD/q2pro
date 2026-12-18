project('q2pro', 'c',
  license: 'GPL-2.0-or-later',
  version: run_command(find_program('python3'), 'version.py', check: true).stdout().strip(),
  meson_version: '>= 0.59.0',
  default_options: [
    'c_std=c11',
    'buildtype=debugoptimized',
  ],
)

common_src = [
  'src/common/bsp.c',
  'src/common/bsp_contact.c',
  'src/common/cmd.c',
  'src/common/cmodel.c',
  'src/common/common.c',
  'src/common/crc.c',
  'src/common/cvar.c',
  'src/common/error.c',
  'src/common/field.c',
  'src/common/fifo.c',
  'src/common/files.c',
  'src/common/hash_map.c',
  'src/common/math.c',
  'src/common/mdfour.c',
  'src/common/msg.c',
  'src/common/net/chan.c',
  'src/common/net/net.c',
  'src/common/pmove/common.c',
  'src/common/pmove/new.c',
  'src/common/pmove/old.c',
  'src/common/prompt.c',
  'src/common/sizebuf.c',
  'src/common/utils.c',
  'src/common/zone.c',
  'src/shared/shared.c',
]

client_src = [
  'src/client/ascii.c',
  'src/client/console.c',
  'src/client/demo.c',
  'src/client/download.c',
  'src/client/effects.c',
  'src/client/entities.c',
  'src/client/input.c',
  'src/client/keys.c',
  'src/client/locs.c',
  'src/client/main.c',
  'src/client/newfx.c',
  'src/client/parse.c',
  'src/client/precache.c',
  'src/client/predict.c',
  'src/client/refresh.c',
  'src/client/screen.c',
  'src/client/sound/main.c',
  'src/client/sound/mem.c',
  'src/client/sound/synth.c',
  'src/client/tent.c',
  'src/client/view.c',
  'src/client/weather.c',
  'src/common/async.c',
  'src/server/commands.c',
  'src/server/entities.c',
  'src/server/game.c',
  'src/server/init.c',
  'src/server/main.c',
  'src/server/send.c',
  'src/server/user.c',
  'src/server/world.c',
  'src/shared/m_flash.c',
]

ui_src = [
  'src/client/ui/demos.c',
  'src/client/ui/menu.c',
  'src/client/ui/playerconfig.c',
  'src/client/ui/playerskins.c',
  'src/client/ui/playermodels.c',
  'src/client/ui/script.c',
  'src/client/ui/servers.c',
  'src/client/ui/ui.c',
]

refresh_src = [
  'src/refresh/backend.c',
  'src/refresh/draw.c',
  'src/refresh/gl_device.c',
  'src/refresh/heathaze.c',
  'src/refresh/hq2x.c',
  'src/refresh/images.c',
  'src/refresh/legacy.c',
  'src/refresh/main.c',
  'src/refresh/mesh.c',
  'src/refresh/models.c',
  'src/refresh/qgl.c',
  'src/refresh/shader.c',
  'src/refresh/sky.c',
  'src/refresh/snow.c',
  'src/refresh/snow_gl.c',
  'src/refresh/state.c',
  'src/refresh/surf.c',
  'src/refresh/tess.c',
  'src/refresh/texture.c',
  'src/refresh/world.c',
]

server_src = [
  'src/client/null.c',
  'src/server/commands.c',
  'src/server/entities.c',
  'src/server/game.c',
  'src/server/init.c',
  'src/server/main.c',
  'src/server/send.c',
  'src/server/user.c',
  'src/server/world.c',
]

game_src = [
  'src/game/g_ai.c',
  'src/game/g_chase.c',
  'src/game/g_cmds.c',
  'src/game/g_combat.c',
  'src/game/g_func.c',
  'src/game/g_items.c',
  'src/game/g_main.c',
  'src/game/g_misc.c',
  'src/game/g_monster.c',
  'src/game/g_phys.c',
  'src/game/g_ptrs.c',
  'src/game/g_save.c',
  'src/game/g_spawn.c',
  'src/game/g_svcmds.c',
  'src/game/g_target.c',
  'src/game/g_trigger.c',
  'src/game/g_turret.c',
  'src/game/g_utils.c',
  'src/game/g_weapon.c',
  'src/game/m_actor.c',
  'src/game/m_berserk.c',
  'src/game/m_boss2.c',
  'src/game/m_boss31.c',
  'src/game/m_boss32.c',
  'src/game/m_boss3.c',
  'src/game/m_brain.c',
  'src/game/m_chick.c',
  'src/game/m_flipper.c',
  'src/game/m_float.c',
  'src/game/m_flyer.c',
  'src/game/m_gladiator.c',
  'src/game/m_gunner.c',
  'src/game/m_hover.c',
  'src/game/m_infantry.c',
  'src/game/m_insane.c',
  'src/game/m_medic.c',
  'src/game/m_move.c',
  'src/game/m_mutant.c',
  'src/game/m_parasite.c',
  'src/game/m_soldier.c',
  'src/game/m_supertank.c',
  'src/game/m_tank.c',
  'src/game/p_client.c',
  'src/game/p_hud.c',
  'src/game/p_trail.c',
  'src/game/p_view.c',
  'src/game/p_weapon.c',
  'src/shared/m_flash.c',
  'src/shared/shared.c',
]

cc = meson.get_compiler('c')

win32 = host_machine.system() == 'windows'
x86 = host_machine.cpu_family() == 'x86'

cpuremap = {
  'x86': win32 ? 'x86' : 'i386',
  'aarch64': 'arm64',
}

cpu = host_machine.cpu_family()
if cpu in cpuremap
  cpu = cpuremap[cpu]
endif

if win32
  sys = cpu.endswith('64') ? 'Win64' : 'Win32'
else
  sys = host_machine.system()
  if sys.endswith('bsd')
    sys = sys.substring(0, -3) + sys.substring(-3).to_upper()
  endif
  sys = sys[0].to_upper() + sys.substring(1)
endif

datadir = '.'
libdir = '.'
homedir = ''

system_wide = not win32 and get_option('system-wide')
if system_wide
  datadir = get_option('prefix') / get_option('datadir') / meson.project_name()
  libdir = get_option('prefix') / get_option('libdir') / meson.project_name()
  homedir = get_option('homedir')
endif

common_args = ['-DHAVE_CONFIG_H']
if win32
  common_args += '-D_USE_MATH_DEFINES'
else
  common_args += '-D_GNU_SOURCE'
endif

engine_args = []
if win32
  engine_args += '-D_WIN32_WINNT=0x0601'
endif

common_link_args = []
exe_link_args = []
dll_link_args = []

if cc.get_argument_syntax() == 'gcc'
  if x86
    add_global_arguments('-msse2', '-mfpmath=sse', language: 'c')
  endif

  test_args = [
    '-Werror=vla',
    '-Wformat-security',
    '-Wno-microsoft-anon-tag',
    '-Wpointer-arith',
    '-Wstrict-prototypes',
    '-fms-extensions',
    '-fno-common',
    '-fno-math-errno',
    '-fno-trapping-math',
    '-fsigned-char',
  ]

  common_args += cc.get_supported_arguments(test_args)
  engine_args += cc.get_supported_arguments(['-Wmissing-prototypes'])

  if win32
    common_args += '-D__USE_MINGW_ANSI_STDIO=1'
    common_link_args += '-Wl,--nxcompat,--dynamicbase'

    if cpu == 'x86_64'
      exe_link_args += '-Wl,--high-entropy-va,--image-base=0x140000000'
      dll_link_args += '-Wl,--high-entropy-va,--image-base=0x180000000'
    endif

    dll_link_args += '-static-libgcc'
  endif
elif cc.get_id() == 'msvc'
  common_args += ['/wd4146', '/wd4244', '/wd4305']
endif

add_project_arguments(common_args, language: 'c')
add_project_link_arguments(common_link_args, language: 'c')

config = configuration_data()

texture_formats = []

fallback_opt = ['default_library=static']

zlib = dependency('zlib',
  fallback:        'zlib-ng',
  required:        get_option('zlib'),
  default_options: fallback_opt + [ 'tests=disabled', 'zlib-compat=true', 'force-sse2=true' ],
)

if not zlib.found()
  warning('zlib not found, client will be unable to connect to protocol 35 servers')
endif

png = dependency('libpng',
  version:         '>= 1.6.11',
  required:        get_option('libpng'),
  default_options: fallback_opt,
)
if png.found()
  texture_formats += 'png'
endif

config.set10('USE_ZLIB', zlib.found())
config.set10('USE_PNG', png.found())

curl = dependency('libcurl',
  version:         '>= 7.68.0',
  required:        get_option('libcurl'),
  default_options: fallback_opt,
)

if curl.found()
  client_src += 'src/client/http.c'
  config.set10('USE_CURL', true)

  # Only the headers are needed when libcurl is loaded at runtime. See
  # load_curl() in src/client/http.c.
  if get_option('curl-dlopen')
    if win32
      error('curl-dlopen is only supported on Unix-like systems')
    endif
    config.set10('USE_CURL_DLOPEN', true)
    curl = curl.partial_dependency(compile_args: true, includes: true)
  endif
endif

sdl2 = dependency('sdl2', required: get_option('sdl2'))
if sdl2.found()
  client_src += 'src/unix/video/sdl.c'
  config.set('USE_SDL', 'USE_CLIENT')
endif

common_deps = [zlib]
client_deps = [png, curl, sdl2]
server_deps = []
game_deps = [zlib]

vulkan = dependency('vulkan', required: false)
if host_machine.system() == 'windows' and not (vulkan.found() and
    cc.has_header('vulkan/vulkan.h', dependencies: vulkan))
  # The Windows backend loads vulkan-1.dll dynamically, so cross builds only
  # need the platform-independent Vulkan headers.  Linux distributions
  # commonly install those in /usr/include without providing a MinGW pkg-config
  # file, and a cross build that uses the host's pkg-config finds the Linux
  # package, whose include path /usr/include pkg-config omits.  Search that
  # directory after the MinGW compiler's native headers so standard C and
  # Windows headers still come from the cross toolchain.
  vulkan = dependency('', required: false)
  vulkan_header_args = ['-idirafter', '/usr/include']
  if cc.has_header('vulkan/vulkan.h', args: vulkan_header_args)
    vulkan = declare_dependency(compile_args: vulkan_header_args)
  endif
endif
if get_option('vulkan').enabled() and not vulkan.found()
  error('Vulkan support was enabled, but Vulkan headers were not found')
endif
# The shaders are compiled to SPIR-V at build time, so Vulkan also needs
# glslc (from shaderc) or glslangValidator (from glslang). With vulkan=auto,
# a missing compiler leaves Vulkan out instead of failing the build.
if vulkan.found()
  # Ubuntu 22.04 and some other distributions package glslangValidator but
  # not glslc; vk_shader.py drives either one.
  glslc = find_program('glslc', 'glslangValidator', required: get_option('vulkan'))
  if not glslc.found()
    vulkan = dependency('', required: false)
  endif
endif
if vulkan.found()
  vulkan_rt_headers = cc.has_header_symbol(
    'vulkan/vulkan.h',
    'VK_KHR_RAY_QUERY_EXTENSION_NAME',
    dependencies: vulkan,
  )
  if get_option('vulkan-raytracing').enabled() and not vulkan_rt_headers
    error('Vulkan ray tracing was enabled, but the Vulkan headers are too old')
  endif
  config.set10('USE_VULKAN_RAYTRACING',
    vulkan_rt_headers and not get_option('vulkan-raytracing').disabled())
  vk_shader_headers = []
  foreach shader : ['vk_rect.vert', 'vk_rect.frag', 'vk_vignette.vert',
                    'vk_tex.vert', 'vk_tex.frag',
                    'vk_waterwarp.frag', 'vk_heathaze.frag',
                    'vk_heathaze_depth.frag', 'vk_shafts_add.frag',
                    'vk_refraction.vert', 'vk_refraction.frag',
                    'vk_bloom_downscale.frag', 'vk_bloom_blur.frag',
                    'vk_ssr.vert', 'vk_ssr.frag', 'vk_ssr_resolve.frag',
                    'vk_contact.frag',
                    'vk_scene.frag',
                    'vk_color3d.vert', 'vk_color3d.frag',
                    'vk_snow.vert',
                    'vk_world.vert', 'vk_world.frag', 'vk_world_alpha.frag',
                    'vk_world_lit.vert', 'vk_world_lit.frag',
                    'vk_world_lit_alpha.frag',
                    'vk_world_pixel.vert', 'vk_world_pixel.frag',
                    'vk_world_pixel_alpha.frag',
                    'vk_world_pixel_glow.frag',
                    'vk_world_pixel_glow_alpha.frag',
                    'vk_world_glow.frag',
                    'vk_alias.vert', 'vk_alias.frag',
                    'vk_alias_shadow.vert',
                    'vk_alias_shadow.frag']
    vk_shader_headers += custom_target(shader.underscorify() + '_spv_h',
      input: 'src/refresh' / shader,
      output: shader.underscorify() + '_spv.h',
      command: [find_program('python3'), files('src/refresh/vk_shader.py'),
                glslc, '@INPUT@', '@OUTPUT@'],
    )
  endforeach
  vk_shader_headers += custom_target('vk_alias_alpha_frag_spv_h',
    input: 'src/refresh/vk_alias.frag',
    output: 'vk_alias_alpha_frag_spv.h',
    command: [find_program('python3'), files('src/refresh/vk_shader.py'),
              glslc, '@INPUT@', '@OUTPUT@', '-DALPHA_TEST=1'],
  )
  # Variants of the snow cover's fragment shader: [output, defines, needs
  # ray tracing]. Ray queries need SPIR-V for Vulkan 1.2.
  foreach snow_shader : [
    ['vk_snow_frag_spv.h', [], false],
    ['vk_snow_full_frag_spv.h', ['-DSNOW_FULL=1'], false],
    ['vk_puddle_frag_spv.h', ['-DPUDDLE=1'], false],
    ['vk_snow_rt_frag_spv.h', ['-DSNOW_RT=1'], true],
    ['vk_snow_full_rt_frag_spv.h', ['-DSNOW_FULL=1', '-DSNOW_RT=1'], true],
  ]
    if snow_shader[2] and config.get('USE_VULKAN_RAYTRACING', 0) == 0
      continue
    endif
    vk_shader_headers += custom_target(snow_shader[0].underscorify(),
      input: 'src/refresh/vk_snow.frag',
      output: snow_shader[0],
      command: [find_program('python3'), files('src/refresh/vk_shader.py'),
                glslc, '@INPUT@', '@OUTPUT@'] +
               (snow_shader[2] ? ['--target-env=vulkan1.2'] : []) + snow_shader[1],
    )
  endforeach
  if config.get('USE_VULKAN_RAYTRACING', 0) != 0
    # Ray queries need SPIR-V for Vulkan 1.2. Several variants are built from
    # one source: [output, source, defines].
    foreach rt_shader : [
      ['vk_rt_ao_bake_vert_spv.h', 'vk_rt_ao_bake.vert', []],
      ['vk_rt_ao_bake_frag_spv.h', 'vk_rt_ao_bake.frag', []],
      ['vk_rt_contact_bake_frag_spv.h', 'vk_rt_contact_bake.frag', []],
      ['vk_light_shafts_frag_spv.h', 'vk_light_shafts.frag', []],
      ['vk_world_pixel_rt_vert_spv.h', 'vk_world_pixel_rt.vert', []],
      ['vk_world_lit_rt_frag_spv.h', 'vk_world_lit_rt.frag', []],
      ['vk_world_pixel_rt_frag_spv.h', 'vk_world_pixel_rt.frag', []],
      ['vk_world_pixel_rt_alpha_frag_spv.h', 'vk_world_pixel_rt.frag',
       ['-DRT_ALPHA_TEST=1']],
      ['vk_world_pixel_rt_glow_frag_spv.h', 'vk_world_pixel_rt.frag',
       ['-DRT_GLOWMAP=1']],
      ['vk_world_pixel_rt_glow_alpha_frag_spv.h', 'vk_world_pixel_rt.frag',
       ['-DRT_GLOWMAP=1', '-DRT_ALPHA_TEST=1']],
      ['vk_world_pixel_rt_quad_frag_spv.h', 'vk_world_pixel_rt.frag',
       ['-DRT_QUAD_SHARING=1']],
      ['vk_world_pixel_rt_quad_glow_frag_spv.h', 'vk_world_pixel_rt.frag',
       ['-DRT_QUAD_SHARING=1', '-DRT_GLOWMAP=1']],
    ]
      vk_shader_headers += custom_target(rt_shader[0].underscorify(),
        input: 'src/refresh' / rt_shader[1],
        output: rt_shader[0],
        command: [find_program('python3'), files('src/refresh/vk_shader.py'),
                  glslc, '@INPUT@', '@OUTPUT@', '--target-env=vulkan1.2'] +
                 rt_shader[2],
      )
    endforeach
  endif
  common_deps += vulkan.partial_dependency(compile_args: true, includes: true)
  refresh_src += ['src/refresh/vk_backend.c', vk_shader_headers]
  refresh_src += ['src/refresh/vk_snow.c']
  refresh_src += ['src/refresh/vk_device.c']
  refresh_src += ['src/refresh/vk_rt.c']
  refresh_src += ['src/refresh/vk_world_load.c']
  refresh_src += ['src/refresh/vk_world.c']
  refresh_src += ['src/refresh/vk_entity.c']
  refresh_src += ['src/refresh/vk_particles.c']
  refresh_src += ['src/refresh/vk_postprocess.c']
  refresh_src += ['src/refresh/vk_draw2d.c']
  refresh_src += ['src/refresh/vk_texture.c']
  refresh_src += ['src/refresh/vk_material.c']
  refresh_src += ['src/refresh/vk_pipeline.c']
  refresh_src += ['src/refresh/vk_model.c']
  config.set10('USE_VULKAN', true)
endif

jpeg = dependency('libjpeg',
  required:        get_option('libjpeg'),
  default_options: fallback_opt + [ 'jpeg-turbo=disabled', 'tests=disabled' ]
)
if jpeg.found()
  if jpeg.type_name() == 'internal'
    has_rgba = true
  else
    has_rgba = cc.has_header_symbol('jpeglib.h', 'JCS_EXT_RGBA',
      prefix:       '#include <stdio.h>',
      dependencies: jpeg,
      required:     get_option('libjpeg'))
  endif
  if has_rgba
    client_deps += jpeg
    texture_formats += 'jpg'
    config.set10('USE_JPG', true)
  endif
endif

if get_option('tga')
  texture_formats += 'tga'
endif

openal = dependency('openal',
  version:         '>= 1.18.0',
  required:        get_option('openal'),
  default_options: fallback_opt,
)
if openal.found()
  client_src += [ 'src/client/sound/al.c', 'src/client/sound/qal.c' ]
  client_deps += openal.partial_dependency(compile_args: true, includes: true)
  config.set10('USE_OPENAL', true)

  if get_option('qal-hard-linked')
    config.set('QAL_HARD_LINKED', true)

    if win32
      # OpenAL Soft only builds with CMake, so it is compiled beforehand and
      # linked from a prefix. See .ci/build-openal-windows.sh.
      qal_static_prefix = get_option('qal-static-prefix')
      if qal_static_prefix == ''
        error('qal-hard-linked on Windows requires qal-static-prefix')
      endif

      client_deps += declare_dependency(
        compile_args: [
          '-DAL_LIBTYPE_STATIC',
          '-I' + qal_static_prefix / 'include',
        ],
        link_args: [
          '-L' + qal_static_prefix / 'lib',
          '-l:libOpenAL32.a',
          # Name the archives so that the C++ runtime goes into the executable
          # and no extra DLLs have to be shipped with it.
          '-l:libstdc++.a',
          '-l:libwinpthread.a',
          '-lavrt',
        ],
      )
    else
      client_deps += openal
    endif
  endif
endif

# require FFmpeg >= 5.1.3
avcodec_opt = get_option('avcodec')
avcodec = dependency('libavcodec', version: '>= 59.37.100', required: avcodec_opt)
avformat = dependency('libavformat', version: '>= 59.27.100', required: avcodec_opt)
avutil = dependency('libavutil', version: '>= 57.28.100', required: avcodec_opt)
swresample = dependency('libswresample', version: '>= 4.7.100', required: avcodec_opt)
swscale = dependency('libswscale', version: '>= 6.7.100', required: avcodec_opt)
if avcodec.found() and avformat.found() and avutil.found() and swresample.found() and swscale.found()
  client_src += ['src/client/cin.c', 'src/client/sound/ogg.c']
  client_deps += [avcodec, avformat, avutil, swresample, swscale]
  config.set10('USE_AVCODEC', true)
endif

if win32
  subdir('src/windows')
else
  subdir('src/unix')
endif

if get_option('client-gtv')
  client_src += 'src/client/gtv.c'
  config.set10('USE_CLIENT_GTV', true)
endif

if get_option('client-ui')
  client_src += ui_src
  config.set10('USE_UI', true)
  if system_wide
    install_data('src/client/ui/q2pro.menu', install_dir: datadir / get_option('base-game'))
  endif
endif

if get_option('software-sound').require(win32 or sdl2.found()).allowed()
  client_src += 'src/client/sound/dma.c'
  if sdl2.found()
    client_src += 'src/unix/sound/sdl.c'
  endif
  config.set10('USE_SNDDMA', true)
elif not openal.found()
  warning('Neither software sound nor OpenAL enabled, this is not supported')
endif

if get_option('anticheat-server')
  server_src += 'src/server/ac.c'
  config.set('USE_AC_SERVER', 'USE_SERVER')
endif

if get_option('mvd-server')
  common_src += 'src/server/mvd.c'
  config.set10('USE_MVD_SERVER', true)
endif

if get_option('mvd-client')
  common_src += [
    'src/server/mvd/client.c',
    'src/server/mvd/game.c',
    'src/server/mvd/parse.c'
  ]
  config.set10('USE_MVD_CLIENT', true)
endif

if get_option('save-games')
  common_src += 'src/server/save.c'
  config.set10('USE_SAVEGAMES', true)
endif

if get_option('system-console')
  if not win32
    common_src += 'src/unix/tty.c'
  endif
  config.set10('USE_SYSCON', true)
endif

if get_option('tests')
  common_src += 'src/common/tests.c'
  config.set10('USE_TESTS', true)
endif

if get_option('debug')
  refresh_src += 'src/refresh/debug.c'
endif

if get_option('game-abi-hack').require(x86 and cc.get_id() == 'gcc' and cc.has_argument('-mstackrealign')).allowed()
  config.set10('USE_GAME_ABI_HACK', true)
  engine_args += '-mstackrealign'
endif

executable('q2pro', common_src, client_src, refresh_src,
  dependencies:          common_deps + client_deps,
  include_directories:   'inc',
  gnu_symbol_visibility: 'hidden',
  win_subsystem:         'windows,6.0',
  link_args:             exe_link_args,
  c_args:                ['-DUSE_CLIENT=1', '-DUSE_REF=1', engine_args],
  install:               system_wide,
)

q2proded = executable('q2proded', common_src, server_src,
  dependencies:          common_deps + server_deps,
  include_directories:   'inc',
  gnu_symbol_visibility: 'hidden',
  win_subsystem:         'console,6.0',
  link_args:             exe_link_args,
  c_args:                ['-DUSE_SERVER=1', engine_args],
  install:               system_wide,
)

if get_option('tests')
  # Runs the built-in string, path and checksum checks (`meson test`).
  test('self-tests', find_program('python3'),
    args:    [files('tests/self-tests.py'), q2proded],
    timeout: 120,
  )
endif

shared_library('game' + cpu, game_src,
  name_prefix:           '',
  dependencies:          game_deps,
  include_directories:   'inc',
  gnu_symbol_visibility: 'hidden',
  link_args:             dll_link_args,
  # Original game code assigns gi.soundindex() to otherwise unused globals. The
  # call precaches the sound, so the assignments have to stay.
  c_args:                cc.get_supported_arguments('-Wno-unused-but-set-global'),
  install:               system_wide,
  install_dir:           libdir / get_option('base-game'),
  override_options:      get_option('game-build-options'),
)

# Windows version resources take four numbers, so reduce the version to those.
if meson.project_version().startswith('v')
  version_numbers = meson.project_version().substring(1).split('-')[0].split('.') + ['0']
else
  version_numbers = [meson.project_version().substring(1).split('~')[0], '0', '0', '0']
endif

config.set('VERSION_NUMBERS',     ','.join(version_numbers))
config.set_quoted('VERSION',      meson.project_version())
config.set_quoted('CPUSTRING',    cpu)
config.set_quoted('BUILDSTRING',  sys)
config.set_quoted('BASEGAME',     get_option('base-game'))
if get_option('config-file') != ''
  config.set_quoted('COM_CONFIG_CFG', get_option('config-file'))
endif
config.set_quoted('DEFGAME',      get_option('default-game'))
if not win32
  config.set_quoted('DATADIR',    datadir)
  config.set_quoted('LIBDIR',     libdir)
  config.set_quoted('HOMEDIR',    homedir)
endif
config.set_quoted('R_TEXTURE_FORMATS', ' '.join(texture_formats))
config.set_quoted('VID_GEOMETRY', get_option('vid-geometry'))
config.set_quoted('VID_MODELIST', get_option('vid-modelist'))

config.set10('USE_AUTOREPLY',     get_option('auto-reply'))
config.set10('USE_DEBUG',         get_option('debug'))
config.set10('USE_FPS',           get_option('variable-fps'))
config.set10('USE_GLES',          get_option('opengl-es1'))
config.set10('USE_ICMP',          get_option('icmp-errors').require(win32 or cc.has_header('linux/errqueue.h')).allowed())
config.set10('USE_MD3',           get_option('md3'))
config.set10('USE_MD5',           get_option('md5'))
config.set10('USE_PACKETDUP',     get_option('packetdup-hack'))
config.set10('USE_TGA',           get_option('tga'))
config.set10('USE_' + host_machine.endian().to_upper() + '_ENDIAN', true)

if host_machine.system() == 'darwin'
  config.set_quoted('DEFGLPROFILE', 'gl3.2')
elif get_option('opengl-es1')
  config.set_quoted('DEFGLPROFILE', 'es1')
else
  config.set_quoted('DEFGLPROFILE', '')
endif

# protocol extensions are always on
config.set10('USE_PROTOCOL_EXTENSIONS', true)

# new game API flag is *always on* for engine,
# and can be enabled here for game as well
if get_option('game-new-api')
  config.set10('USE_NEW_GAME_API', true)
endif

configure_file(output: 'config.h', configuration: config)

if system_wide
  summary({'datadir': datadir, 'libdir': libdir, 'homedir': homedir}, section: 'Directories')
endif

summary({
  'anticheat-server'   : config.get('USE_AC_SERVER', '') != '',
  'auto-reply'         : config.get('USE_AUTOREPLY', 0) != 0,
  'avcodec'            : config.get('USE_AVCODEC', 0) != 0,
  'client-gtv'         : config.get('USE_CLIENT_GTV', 0) != 0,
  'client-ui'          : config.get('USE_UI', 0) != 0,
  'debug'              : config.get('USE_DEBUG', 0) != 0,
  'game-abi-hack'      : config.get('USE_GAME_ABI_HACK', 0) != 0,
  'game-new-api'       : config.get('USE_NEW_GAME_API', 0) != 0,
  'icmp-errors'        : config.get('USE_ICMP', 0) != 0,
  'libcurl'            : config.get('USE_CURL', 0) != 0,
  'curl-dlopen'        : config.get('USE_CURL_DLOPEN', 0) != 0,
  'libjpeg'            : config.get('USE_JPG', 0) != 0,
  'libpng'             : config.get('USE_PNG', 0) != 0,
  'md3'                : config.get('USE_MD3', 0) != 0,
  'md5'                : config.get('USE_MD5', 0) != 0,
  'mvd-client'         : config.get('USE_MVD_CLIENT', 0) != 0,
  'mvd-server'         : config.get('USE_MVD_SERVER', 0) != 0,
  'openal'             : config.get('USE_OPENAL', 0) != 0,
  'packetdup-hack'     : config.get('USE_PACKETDUP', 0) != 0,
  'save-games'         : config.get('USE_SAVEGAMES', 0) != 0,
  'sdl2'               : config.get('USE_SDL', '') != '',
  'software-sound'     : config.get('USE_SNDDMA', 0) != 0,
  'system-console'     : config.get('USE_SYSCON', 0) != 0,
  'tests'              : config.get('USE_TESTS', 0) != 0,
  'tga'                : config.get('USE_TGA', 0) != 0,
  'variable-fps'       : config.get('USE_FPS', 0) != 0,
  'vulkan'             : config.get('USE_VULKAN', 0) != 0,
  'vulkan ray tracing' : config.get('USE_VULKAN_RAYTRACING', 0) != 0,
  'wayland'            : config.get('USE_WAYLAND', 0) != 0,
  'windows-crash-dumps': config.get('USE_DBGHELP', 0) != 0,
  'windows-egl'        : config.get('USE_WIN32EGL', 0) != 0,
  'windows-service'    : config.get('USE_WINSVC', '') != '',
  'x11'                : config.get('USE_X11', 0) != 0,
  'zlib'               : config.get('USE_ZLIB', 0) != 0,
  }, section: 'Features', bool_yn: true)
