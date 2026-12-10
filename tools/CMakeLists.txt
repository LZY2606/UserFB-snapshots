add_executable(fpalign fpalign.cpp)
target_include_directories(fpalign PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src ${CMAKE_BINARY_DIR})
target_link_libraries(fpalign chromaprint)
