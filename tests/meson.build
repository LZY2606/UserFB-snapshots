pymod = import('python')
py_exe = pymod.find_installation('python3', required: tests)

tests_req = py_exe.found()

if tests_req
  test(
    'ZydisRegression',
    py_exe,
    args: [
      files('regression.py'),
      'test',
      zydisinfo_exe,
    ],
    workdir: meson.current_source_dir(),
  )

  test(
    'ZydisRegressionEncoder',
    py_exe,
    args: [
      files('regression_encoder.py'),
      zydisfuzzreencoding_exe,
      zydisfuzzencoder_exe,
      zydistestencoderabsolute_exe,
    ],
    workdir: meson.current_source_dir(),
  )
endif

if decoder.enabled()
  memoryplan_test_exe = executable(
    'ZydisMemoryPlanTest',
    files('MemoryPlanTest.c'),
    dependencies: [zydis_dep],
    build_by_default: tests,
  )
  if tests
    test('ZydisMemoryPlanRegression', memoryplan_test_exe)
  endif
endif

summary(
  {'tests': tests_req},
  section: 'Features',
)
