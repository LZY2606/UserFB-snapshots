#----------------------------------------------------------------
# Generated CMake target import file.
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "safestring_shared" for configuration ""
set_property(TARGET safestring_shared APPEND PROPERTY IMPORTED_CONFIGURATIONS NOCONFIG)
set_target_properties(safestring_shared PROPERTIES
  IMPORTED_LOCATION_NOCONFIG "${_IMPORT_PREFIX}/lib/libsafestring_shared.1.3.0.dylib"
  IMPORTED_SONAME_NOCONFIG "@rpath/libsafestring_shared.1.3.0.dylib"
  )

list(APPEND _cmake_import_check_targets safestring_shared )
list(APPEND _cmake_import_check_files_for_safestring_shared "${_IMPORT_PREFIX}/lib/libsafestring_shared.1.3.0.dylib" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
