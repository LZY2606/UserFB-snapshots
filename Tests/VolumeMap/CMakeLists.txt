add_executable(VolumeMapTests
	  VolumeMapTests.cpp
)
add_dependencies(VolumeMapTests SPlisHSPlasH)
target_include_directories(VolumeMapTests PRIVATE ${PROJECT_SOURCE_DIR}/extern/Catch2)
target_link_libraries(VolumeMapTests PRIVATE SPlisHSPlasH)

set_target_properties(VolumeMapTests PROPERTIES FOLDER "Tests")
set_target_properties(VolumeMapTests PROPERTIES DEBUG_POSTFIX ${CMAKE_DEBUG_POSTFIX})
set_target_properties(VolumeMapTests PROPERTIES RELWITHDEBINFO_POSTFIX ${CMAKE_RELWITHDEBINFO_POSTFIX})
set_target_properties(VolumeMapTests PROPERTIES MINSIZEREL_POSTFIX ${CMAKE_MINSIZEREL_POSTFIX})
