file(REMOVE_RECURSE
  ".1.3.0"
  "libsafestring_shared.1.3.0.dylib"
  "libsafestring_shared.dylib"
  "libsafestring_shared.pdb"
)

# Per-language clean rules from dependency scanning.
foreach(lang C)
  include(CMakeFiles/safestring_shared.dir/cmake_clean_${lang}.cmake OPTIONAL)
endforeach()
