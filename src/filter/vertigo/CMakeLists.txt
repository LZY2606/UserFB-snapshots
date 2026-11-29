set (SOURCES vertigo.c ../common/camera_motion.c)
set (TARGET vertigo)

if (MSVC)
  set (SOURCES ${SOURCES} ${FREI0R_DEF})
endif (MSVC)

add_library (${TARGET}  MODULE ${SOURCES})
target_include_directories (${TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common)
set_target_properties (${TARGET} PROPERTIES PREFIX "")

install (TARGETS ${TARGET} LIBRARY DESTINATION ${LIBDIR})
