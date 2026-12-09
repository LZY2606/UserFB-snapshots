include_directories (${Gist_SOURCE_DIR}/src)
include_directories (${Gist_SOURCE_DIR}/libs/kiss_fft130)

add_executable (feature_scan
    feature_scan.cpp
    ${Gist_SOURCE_DIR}/libs/kiss_fft130/kiss_fft.c
    )

target_link_libraries (feature_scan Gist)
