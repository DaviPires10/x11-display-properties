resources = gnome.compile_resources(
  'x11-display-properties-resources',
  'x11-display-properties.gresource.xml',
  source_dir: meson.current_source_dir(),
  c_name: 'display',
  export: true
)

resources_dep = declare_dependency(sources: resources)

desktop = 'x11-display-properties.desktop'

i18n.merge_file(
  type: 'desktop',
  input: desktop + '.in',
  output: desktop,
  po_dir: po_dir,
  install: true,
  install_dir: desktopdir
)
