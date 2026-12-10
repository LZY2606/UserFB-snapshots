file(REMOVE_RECURSE
  "libjxl_extras_codec-static.a"
  "libjxl_extras_codec-static.pdb"
)

# Per-language clean rules from dependency scanning.
foreach(lang CXX)
  include(CMakeFiles/jxl_extras_codec-static.dir/cmake_clean_${lang}.cmake OPTIONAL)
endforeach()
