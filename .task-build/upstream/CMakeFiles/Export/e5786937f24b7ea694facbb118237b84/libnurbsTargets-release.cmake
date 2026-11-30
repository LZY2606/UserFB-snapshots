#----------------------------------------------------------------
# Generated CMake target import file for configuration "Release".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "libnurbs::libnurbs" for configuration "Release"
set_property(TARGET libnurbs::libnurbs APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)
set_target_properties(libnurbs::libnurbs PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_RELEASE "CXX"
  IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/lib/liblibnurbs.a"
  )

list(APPEND _cmake_import_check_targets libnurbs::libnurbs )
list(APPEND _cmake_import_check_files_for_libnurbs::libnurbs "${_IMPORT_PREFIX}/lib/liblibnurbs.a" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
