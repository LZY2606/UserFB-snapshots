#----------------------------------------------------------------
# Generated CMake target import file for configuration "Debug".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "libtommath" for configuration "Debug"
set_property(TARGET libtommath APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)
set_target_properties(libtommath PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_DEBUG "C"
  IMPORTED_LOCATION_DEBUG "${_IMPORT_PREFIX}/lib/libtommath.a"
  )

list(APPEND _cmake_import_check_targets libtommath )
list(APPEND _cmake_import_check_files_for_libtommath "${_IMPORT_PREFIX}/lib/libtommath.a" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
