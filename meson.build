project(
    'mate-display-properties', 'c',
    version : '1.29.0',
    meson_version : '>= 0.57.0'
)

prefix = get_option('prefix')
bindir = join_paths(prefix, get_option('bindir'))
sbindir = join_paths(prefix, get_option('sbindir'))
datadir = join_paths(prefix, get_option('datadir'))
localedir = join_paths(prefix, get_option('localedir'))
pkgdatadir = join_paths(datadir, meson.project_name())
desktopdir = join_paths(datadir, 'applications')
icondir = join_paths(datadir, 'icons')
policydir = join_paths(datadir, 'polkit-1', 'actions')

cc = meson.get_compiler('c')

common_flags = []

if get_option('buildtype').contains('debug')
  test_cflags = [
    '-Wcast-align',
    '-Wmissing-field-initializers',
    '-Wmissing-declarations',
    '-Wmissing-prototypes',
    '-Wnested-externs',
    '-Wno-strict-aliasing',
    '-Wno-sign-compare'
  ]

  common_flags += cc.get_supported_arguments(test_cflags)
endif

add_project_arguments(common_flags, language: 'c')

gtk_dep = dependency('gtk+-3.0', version: '>= 3.22.0')
gio_dep = dependency('gio-2.0')
glib_dep = dependency('glib-2.0', version: '>= 2.64.0')
mate_desktop_dep = dependency('mate-desktop-2.0', version: '>= 1.27.1')
x11_dep = dependency('x11')
xrandr_dep = dependency('xrandr')

common_deps = [
    gtk_dep,
    gio_dep,
    glib_dep,
    mate_desktop_dep,
    x11_dep,
    xrandr_dep,
]

cflags = [
  '-DDATADIR="@0@"'.format(datadir),
  '-DMATECC_DATA_DIR="@0@"'.format(pkgdatadir),
  '-DSBINDIR="@0@"'.format(sbindir),
  '-DMATELOCALEDIR="@0@"'.format(localedir),
]

i18n = import('i18n')
gnome = import('gnome')

po_dir = join_paths(meson.project_source_root(), 'po')

install_subdir('icons/hicolor',
               install_dir: icondir,
               strip_directory: true)

meson.add_install_script(
  'meson_post_install.py',
  datadir
)

subdir('data')
subdir('src')
subdir('po')
subdir('man')

summary = [
  'configuration summary:',
  '  prefix:         @0@'.format(prefix),
  '  bindir:         @0@'.format(bindir),
  '  sbindir:        @0@'.format(sbindir),
  '  datadir:        @0@'.format(datadir),
  '  desktopdir:     @0@'.format(desktopdir),
  '  policydir:      @0@'.format(policydir),
  '  icondir:        @0@'.format(icondir),
  '  dependencies:   gtk+-3.0, gio-2.0, glib-2.0, mate-desktop-2.0, x11, xrandr'
]
message('\n'.join(summary))
