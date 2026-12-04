file(REMOVE_RECURSE
  ".7"
  "libkvazaar.7.6.0.dylib"
  "libkvazaar.7.dylib"
  "libkvazaar.dylib"
  "libkvazaar.pdb"
)

# Per-language clean rules from dependency scanning.
foreach(lang C CXX)
  include(CMakeFiles/kvazaar.dir/cmake_clean_${lang}.cmake OPTIONAL)
endforeach()
