resources = gnome.compile_resources(
  'mate-display-properties-resources',
  'org.mate.mcc.display.gresource.xml',
  source_dir: meson.current_source_dir(),
  c_name: 'display',
  export: true
)

resources_dep = declare_dependency(sources: resources)

desktop = 'mate-display-properties.desktop'

i18n.merge_file(
  type: 'desktop',
  input: desktop + '.in',
  output: desktop,
  po_dir: po_dir,
  install: true,
  install_dir: desktopdir
)

policy = 'org.mate.randr.policy'

i18n.merge_file(
  input: policy + '.in',
  output: policy,
  po_dir: po_dir,
  install: true,
  install_dir: policydir,
)