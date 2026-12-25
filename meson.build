project('singularity-reader', 'c',
  version: '0.1.0',
  meson_version: '>= 0.59.0'
)

i18n = import('i18n')
add_project_arguments('-DGETTEXT_PACKAGE="singularity-reader"', language: 'c')
subdir('po')

if get_option('legacy_vala')
  add_languages('vala', native: false)

  gnome = import('gnome')

  gtk_dep     = dependency('sit-1')
  gee_dep     = dependency('gee-0.8')
  cairo_dep   = dependency('cairo')
  poppler_dep = dependency('poppler-glib', version: '>= 22.07.0')
  m_dep       = meson.get_compiler('c').find_library('m', required: false)

  libsingularity_dep = dependency('singularity-1.0',
    fallback: ['libsingularity', 'libsingularity_dep']
  )
  pdf_engine_dep = subproject('libsingularity').get_variable('libsingularity_pdf_dep')
  gnutls_dep = dependency('gnutls')

  if not meson.is_subproject() and libsingularity_dep.type_name() == 'internal'
    libsingularity_vapi_dir = join_paths(meson.project_build_root(), 'subprojects', 'libsingularity')
    add_project_arguments(['--vapidir=' + libsingularity_vapi_dir], language: 'vala')
  endif

  vapi_dir = meson.current_source_dir() / 'legacy' / 'vapi'
  poppler_args = ['--vapidir', vapi_dir, '--pkg', 'poppler-glib']
  if poppler_dep.version().version_compare('>= 24.12.0')
    poppler_args += ['-D', 'POPPLER_TEXT_STYLE']
  endif
  if poppler_dep.version().version_compare('>= 25.06.0')
    poppler_args += ['-D', 'POPPLER_INK']
  endif
  if poppler_dep.version().version_compare('>= 25.10.0')
    poppler_args += ['-D', 'POPPLER_DRAW_BELOW']
  endif
  add_project_arguments(poppler_args, language: 'vala')

  subdir('legacy/ui')

  resources = gnome.compile_resources(
    'singularity-reader-resources',
    'legacy/resources/dev.sinty.reader.gresource.xml',
    source_dir: [meson.current_source_dir(), meson.current_build_dir() / 'legacy'],
    dependencies: main_ui
  )

  core_sources = files(
    'legacy/src/geometry.vala',
    'legacy/src/document.vala',
    'legacy/src/annotations.vala',
  )

  export_sources = files(
    'legacy/src/export/zip.vala',
    'legacy/src/export/page_layout.vala',
    'legacy/src/export/exporter.vala',
    'legacy/src/export/text_export.vala',
    'legacy/src/export/sheet_export.vala',
    'legacy/src/export/slide_export.vala',
  )

  signing_sources = files(
    'legacy/src/signing/signing.c',
    'legacy/src/signing/reader-signing.vapi',
    'legacy/src/signing/digital_signer.vala',
    'legacy/src/signing/cert_encryption.vala',
  )

  pro_sources = files(
    'legacy/src/pro/pro_context.vala',
    'legacy/src/pro/inspector_panel.vala',
    'legacy/src/pro/tool_panel.vala',
    'legacy/src/pro/operations.vala',
    'legacy/src/pro/organize_page.vala',
    'legacy/src/pro/comment_page.vala',
    'legacy/src/pro/forms_page.vala',
    'legacy/src/pro/edit_page.vala',
    'legacy/src/pro/redact_page.vala',
    'legacy/src/pro/protect_page.vala',
    'legacy/src/pro/ocr_page.vala',
    'legacy/src/pro/optimize_page.vala',
    'legacy/src/pro/standards_page.vala',
    'legacy/src/pro/bookmarks_page.vala',
    'legacy/src/pro/stamps_page.vala',
    'legacy/src/pro/measure_page.vala',
    'legacy/src/pro/compare_page.vala',
    'legacy/src/pro/attachments_page.vala',
    'legacy/src/pro/batch_page.vala',
    'legacy/src/pro/read_page.vala',
    'legacy/src/pro/reflow_view.vala',
    'legacy/src/pro/export_page.vala',
    'legacy/src/pro/sign_page.vala',
  )

  app_sources = core_sources + files(
    'legacy/src/app.vala',
    'legacy/src/cloud_actions.vala',
    'legacy/src/window.vala',
    'legacy/src/together.vala',
    'legacy/src/collab_bus.vala',
    'legacy/src/page_widget.vala',
    'legacy/src/document_view.vala',
    'legacy/src/render_worker.vala',
    'legacy/src/hairline_fix.vala',
    'legacy/src/sidebar.vala',
    'legacy/src/signatures.vala',
    'legacy/src/annotation_popover.vala',
    'legacy/src/agent_intents.vala',
  ) + export_sources + signing_sources + pro_sources + [resources]

  app_deps = [gtk_dep, gee_dep, cairo_dep, poppler_dep, m_dep, libsingularity_dep, pdf_engine_dep, gnutls_dep, dependency('zlib'), dependency('libsoup-3.0'), dependency('gmodule-2.0')]

  executable('singularity-reader',
    app_sources + files('legacy/src/main.vala'),
    dependencies: app_deps,
    link_args: ['-Wl,-z,lazy'],
    install: true
  )

  executable('singularity-pdf',
    app_sources + files('legacy/src/cli/main.vala'),
    dependencies: app_deps,
    link_args: ['-Wl,-z,lazy'],
    install: true
  )

  shared_module('pdf-thumbnails',
    files('legacy/plugin/pdf_thumbnails.vala', 'legacy/src/hairline_fix.vala'),
    dependencies: [gtk_dep, gee_dep, cairo_dep, poppler_dep, m_dep, libsingularity_dep, pdf_engine_dep, dependency('libpeas-2')],
    install: true,
    install_dir: get_option('libdir') / 'singularity' / 'plugins' / 'pdf-thumbnails'
  )
  reader_test = executable('reader-test',
    core_sources + files('legacy/src/hairline_fix.vala', 'legacy/tests/reader_test.vala'),
    dependencies: [gee_dep, cairo_dep, poppler_dep, m_dep, pdf_engine_dep, dependency('gio-2.0'), dependency('gmodule-2.0')],
    vala_args: ['--pkg', 'cairo', '--pkg', 'posix'],
  )
  test('reader', reader_test)

  signature_test = executable('signature-test',
    files('legacy/tests/signature_test.vala', 'legacy/src/signatures.vala'),
    dependencies: [gtk_dep, gee_dep, cairo_dep, m_dep, libsingularity_dep],
  )
  test('signature', signature_test)

  export_test = executable('export-test',
    export_sources + files('legacy/tests/export_test.vala'),
    dependencies: [gtk_dep, gee_dep, cairo_dep, poppler_dep, m_dep, dependency('gdk-pixbuf-2.0'), dependency('zlib')],
    vala_args: ['--pkg', 'cairo', '--pkg', 'posix'],
  )
  test('export', export_test, env: ['TMPDIR=' + meson.current_build_dir()], timeout: 120)

  signing_test = executable('signing-test',
    signing_sources + files('legacy/tests/signing_test.vala'),
    dependencies: [gee_dep, cairo_dep, m_dep, pdf_engine_dep, gnutls_dep, dependency('gio-2.0')],
    vala_args: ['--pkg', 'cairo'],
  )
  test('signing', signing_test, timeout: 180)

  pro_test = executable('pro-test',
    app_sources + files('legacy/tests/pro_test.vala'),
    dependencies: app_deps,
    vala_args: ['--pkg', 'cairo'],
  )
  test('pro', pro_test, env: ['TMPDIR=' + meson.current_build_dir(), 'GSETTINGS_BACKEND=memory', 'LANGUAGE=en', 'LC_ALL=C.UTF-8'], timeout: 300)

  features_test = executable('features-test',
    app_sources + files('legacy/tests/features_test.vala'),
    dependencies: app_deps,
    vala_args: ['--pkg', 'cairo'],
  )
  test('features', features_test, env: ['TMPDIR=' + meson.current_build_dir(), 'GSETTINGS_BACKEND=memory', 'LANGUAGE=en', 'LC_ALL=C.UTF-8'], timeout: 300)

  cert_encryption_test = executable('cert-encryption-test',
    signing_sources + files('legacy/tests/cert_encryption_test.vala'),
    dependencies: [gee_dep, cairo_dep, m_dep, pdf_engine_dep, gnutls_dep, dependency('gio-2.0')],
    vala_args: ['--pkg', 'cairo'],
  )
  test('cert-encryption', cert_encryption_test, timeout: 120)
else
  foundation_binary = get_option('foundation_binary')
  foundation_pdf = get_option('foundation_pdf')

  if foundation_binary == '' or foundation_pdf == ''
    foundationc = find_program('foundationc')
  endif

  programs = [
    ['singularity-reader', foundation_binary],
    ['singularity-pdf', foundation_pdf],
  ]
  foreach program : programs
    if program[1] == ''
      run_command('foundation', 'package', 'prepare', meson.current_source_dir(), check: true)
      custom_target(program[0],
        output: program[0],
        command: [foundationc, 'build', meson.current_source_dir() / program[0],
                  '--backend', 'llvm', '-o', '@OUTPUT@'],
        build_always_stale: true,
        build_by_default: true,
        install: true,
        install_dir: get_option('bindir')
      )
    else
      install_data(program[1],
        rename: program[0],
        install_mode: 'rwxr-xr-x',
        install_dir: get_option('bindir')
      )
    endif
  endforeach

  foundation_thumbnails = get_option('foundation_thumbnails')
  if foundation_thumbnails == ''
    run_command('foundation', 'package', 'prepare', meson.current_source_dir() / 'plugin', check: true)
    thumbnails_bundle = custom_target('pdf-thumbnails-bundle',
      output: 'pdf-thumbnails-bundle',
      command: [find_program('foundationc'), 'build-library', meson.current_source_dir() / 'plugin',
                '--backend', 'llvm', '--kind', 'shared', '-o', '@OUTPUT@'],
      build_always_stale: true
    )
    custom_target('pdf-thumbnails-module',
      input: thumbnails_bundle,
      output: 'libpdf-thumbnails.so',
      command: ['cp', '@INPUT@' / 'lib' / 'libpdf_thumbnails.so', '@OUTPUT@'],
      build_by_default: true,
      install: true,
      install_dir: get_option('libdir') / 'singularity' / 'plugins' / 'pdf-thumbnails'
    )
  else
    install_data(foundation_thumbnails,
      rename: 'libpdf-thumbnails.so',
      install_mode: 'rwxr-xr-x',
      install_dir: get_option('libdir') / 'singularity' / 'plugins' / 'pdf-thumbnails'
    )
  endif

  install_data(
    'data/icons/symbolic/reader-highlighter-symbolic.svg',
    'data/icons/symbolic/reader-note-symbolic.svg',
    'data/icons/symbolic/reader-pen-symbolic.svg',
    'data/icons/symbolic/reader-select-symbolic.svg',
    'data/icons/symbolic/reader-signature-symbolic.svg',
    install_dir: get_option('datadir') / 'singularity-reader' / 'icons' / 'hicolor' / 'scalable' / 'actions'
  )
endif

install_data('plugin/pdf-thumbnails.plugin',
  install_dir: get_option('libdir') / 'singularity' / 'plugins' / 'pdf-thumbnails'
)

install_data('data/capabilities/dev.sinty.Collab.Pdf1.ini',
  install_dir: get_option('datadir') / 'singularity' / 'capabilities'
)

install_data('data/dev.sinty.reader.desktop',
  install_dir: get_option('datadir') / 'applications'
)

install_data('data/dev.sinty.reader.gschema.xml',
  install_dir: get_option('datadir') / 'glib-2.0' / 'schemas'
)

install_data('data/dev.sinty.reader.json',
  install_dir: get_option('datadir') / 'singularity' / 'app-settings'
)

install_data('data/icons/dev.sinty.reader.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps'
)

iride = find_program('iride', required: get_option('iride'))
if iride.found()
  custom_target('iride-icon',
    input: 'data/icons/iride/iride.json',
    output: 'dev.sinty.reader.iride',
    depend_files: files(
      'data/icons/iride/layers/000.svg',
      'data/icons/iride/layers/001.svg',
      'data/icons/iride/layers/002.svg',
      'data/icons/iride/layers/003.svg',
      'data/icons/iride/layers/004.svg',
      'data/icons/iride/layers/005.svg',
      'data/icons/iride/layers/006.svg',
      'data/icons/iride/layers/007.svg',
      'data/icons/iride/layers/008.svg',
      'data/icons/iride/layers/009.svg',
      'data/icons/iride/layers/010.svg',
      'data/icons/iride/layers/011.svg',
      'data/icons/iride/layers/012.svg',
      'data/icons/iride/layers/013.svg',
      'data/icons/iride/layers/014.svg',
      'data/icons/iride/layers/015.svg',
      'data/icons/iride/layers/016.svg',
      'data/icons/iride/layers/017.svg',
      'data/icons/iride/layers/018.svg',
      'data/icons/iride/layers/019.svg',
      'data/icons/iride/layers/020.svg',
      'data/icons/iride/layers/021.svg',
      'data/icons/iride/layers/022.svg',
      'data/icons/iride/layers/023.svg',
    ),
    command: [iride, 'build', meson.current_source_dir() / 'data' / 'icons' / 'iride', '@OUTPUT@'],
    install: true,
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps'
  )
endif

reader_service_conf = configuration_data()
reader_service_conf.set('bindir', get_option('prefix') / get_option('bindir'))
configure_file(
  input: 'data/dev.sinty.reader.service.in',
  output: 'dev.sinty.reader.service',
  configuration: reader_service_conf,
  install: true,
  install_dir: get_option('datadir') / 'dbus-1' / 'services'
)

install_subdir('guide/C',
  install_dir: get_option('datadir') / 'singularity' / 'help'
)
