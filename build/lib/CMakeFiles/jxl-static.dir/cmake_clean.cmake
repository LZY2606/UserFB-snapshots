file(REMOVE_RECURSE
  "libjxl.a"
  "libjxl.pdb"
)

# Per-language clean rules from dependency scanning.
foreach(lang CXX)
  include(CMakeFiles/jxl-static.dir/cmake_clean_${lang}.cmake OPTIONAL)
endforeach()
