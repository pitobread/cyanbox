# wildchild: the loudness normaliser (Project Wildchild), the C++ behind
# cyanbox/wildchild.h (as stretch). M1 measures: EBU R128 through
# libebur128 over decoded audio, the short-term's 95th percentile, the
# effective blend, the 4x true peak, and the clip-run evidence. The
# processing stages (de-clip, saturation, the limiter) and the re-encode
# follow. Tests: suite 'wildchild'.
cb_wildchild_lib = static_library('cb_wildchild',
    files('loudness.cpp', 'dsp.cpp', 'encode.cpp'),
    include_directories: cb_inc,
    dependencies: [ cb_audio_dep, ebur128_dep, m_dep ],
)
cb_wildchild_dep = declare_dependency(link_with: cb_wildchild_lib,
    dependencies: [ cb_audio_dep, ebur128_dep ])

test_wildchild_loudness = executable('test_wildchild_loudness',
    files('../../tests/wildchild/test_loudness.cpp'),
    include_directories: cb_inc,
    dependencies: [ cb_wildchild_dep, m_dep ],
)
test('wildchild_loudness', test_wildchild_loudness, suite: 'wildchild',
     env: [ 'CB_TEST_DIR=' + meson.current_build_dir() ], timeout: 300)

test_wildchild_dsp = executable('test_wildchild_dsp',
    files('../../tests/wildchild/test_dsp.cpp'),
    include_directories: cb_inc,
    dependencies: [ cb_wildchild_dep, m_dep ],
)
test('wildchild_dsp', test_wildchild_dsp, suite: 'wildchild', timeout: 300)

test_wildchild_encode = executable('test_wildchild_encode',
    files('../../tests/wildchild/test_encode.cpp'),
    include_directories: cb_inc,
    dependencies: [ cb_wildchild_dep, m_dep ],
)
test('wildchild_encode', test_wildchild_encode, suite: 'wildchild',
     env: [ 'CB_TEST_DIR=' + meson.current_build_dir() ], timeout: 300)
