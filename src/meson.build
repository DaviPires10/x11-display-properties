sources = files(
  'xrandr-capplet.c',
  'scrollarea.c',
)

sources += gnome.genmarshal('foo-marshal',
                           prefix: 'foo_marshal',
                           sources: 'foo-marshal.list')

sources += resources

executable(
  'mate-display-properties',
  sources: sources,
  dependencies: common_deps,
  c_args: cflags,
  include_directories: include_directories('..'),
  install: true,
  install_dir: bindir
)

executable(
  'mate-display-properties-install-systemwide',
  sources: 'mate-display-properties-install-systemwide.c',
  dependencies: common_deps,
  c_args: cflags,
  install: true,
  install_dir: sbindir
)