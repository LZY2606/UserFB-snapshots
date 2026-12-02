file(REMOVE_RECURSE
  "libsafestring_static.a"
  "libsafestring_static.pdb"
)

# Per-language clean rules from dependency scanning.
foreach(lang C)
  include(CMakeFiles/safestring_static.dir/cmake_clean_${lang}.cmake OPTIONAL)
endforeach()
