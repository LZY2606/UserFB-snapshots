#----------------------------------------------------------------
# Generated CMake target import file for configuration "Release".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "fastwfc" for configuration "Release"
set_property(TARGET fastwfc APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)
set_target_properties(fastwfc PROPERTIES
  IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/lib/libfastwfc.1.0.0.dylib"
  IMPORTED_SONAME_RELEASE "@rpath/libfastwfc.1.dylib"
  )

list(APPEND _cmake_import_check_targets fastwfc )
list(APPEND _cmake_import_check_files_for_fastwfc "${_IMPORT_PREFIX}/lib/libfastwfc.1.0.0.dylib" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
