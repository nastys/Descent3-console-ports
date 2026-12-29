# Platform layer for KallistiOS, and the files for the disc

# Symbols which the level scripts and the multiplayer modules need from the main program
get_property(DC_SCRIPTS GLOBAL PROPERTY DC_SCRIPTS)
get_property(DC_NETGAMES GLOBAL PROPERTY DC_NETGAMES)
set(DC_MODULES ${DC_SCRIPTS} ${DC_NETGAMES} Direct_TCP_IP)
set(EXPORTS_CPP "${CMAKE_CURRENT_BINARY_DIR}/dc_exports.cpp")
set(MODULE_FILES)
foreach(MODULE ${DC_MODULES})
  list(APPEND MODULE_FILES "$<TARGET_FILE:${MODULE}>")
endforeach()
set(SCRIPT_FILES)
foreach(MODULE ${DC_SCRIPTS})
  list(APPEND SCRIPT_FILES "$<TARGET_FILE:${MODULE}>")
endforeach()
set(NETGAME_FILES)
foreach(MODULE ${DC_NETGAMES})
  list(APPEND NETGAME_FILES "$<TARGET_FILE:${MODULE}>")
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(
  OUTPUT "${EXPORTS_CPP}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/gen_exports.py"
    "$ENV{KOS_CC_BASE}/bin/$ENV{KOS_CC_PREFIX}-nm" "${EXPORTS_CPP}" ${MODULE_FILES}
  DEPENDS gen_exports.py ${DC_MODULES} ${MODULE_FILES}
  COMMENT "Generating symbol table for modules"
  VERBATIM
)

add_library(dreamcast_platform STATIC
  dl/dc_exports.h
  dl/dlfcn.h
  dl/dlfcn_dreamcast.cpp
  fast_memory.c
  hog_io.cpp
  hog_io.h
  network.cpp
  network.h
  save_file.cpp
  save_file.h
  page_pack.cpp
  page_pack.h
  save_pack.cpp
  save_pack.h
  screenshot.cpp
  screenshot.h
  sd_card.cpp
  sd_card.h
  sdl3/sdl3_dreamcast.cpp
  virtual_memory.cpp
  virtual_memory.h
  vq.h
  vq_encode.cpp
  vq_files.cpp
  vq_files.h
  "${EXPORTS_CPP}"
)
target_include_directories(dreamcast_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dreamcast_platform PUBLIC ddebug ZLIB::ZLIB "$ENV{KOS_BASE}/addons/lib/$ENV{KOS_ARCH}/libkosfat.a"
  "$ENV{KOS_BASE}/addons/lib/$ENV{KOS_ARCH}/libppp.a")
target_link_options(dreamcast_platform INTERFACE
  -Wl,--wrap=readdir,--wrap=stat,--wrap=malloc,--wrap=realloc,--wrap=free,--wrap=mm_sbrk,--wrap=arch_abort,--wrap=arch_panic,--wrap=mmu_set_sq_addr,--wrap=cdrom_stream_start,--wrap=cdrom_stream_request -Wl,--section-start=vbss=${DC_VM_BASE})
set_source_files_properties(hog_io.cpp save_file.cpp PROPERTIES COMPILE_DEFINITIONS _GNU_SOURCE) # for fopencookie()
# These only take addresses of functions, whatever their type
set_source_files_properties("${EXPORTS_CPP}" PROPERTIES COMPILE_OPTIONS "-w")

# Everything of ours that goes on the disc. The game data (d3.hog, missions) comes from a retail copy.
set(DISC_DIR "${CMAKE_BINARY_DIR}/disc")
add_custom_target(disc ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${DISC_DIR}/data/scripts" "${DISC_DIR}/netgames" "${DISC_DIR}/online"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SCRIPT_FILES} "${DISC_DIR}/data/scripts"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NETGAME_FILES} "${DISC_DIR}/netgames"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Direct_TCP_IP>" "${DISC_DIR}/online"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${D3_GENERATED_FILES_OUTPUT_DIRECTORY}/d3-${HOG_NAME}.hog" "${DISC_DIR}"
  COMMAND "$ENV{KOS_CC_BASE}/bin/$ENV{KOS_CC_PREFIX}-objcopy" -R .stack -O binary
    "$<TARGET_FILE:Descent3>" "${DISC_DIR}/descent3.bin"
  DEPENDS Descent3 HogFull ${DC_MODULES}
  VERBATIM
)

# What gets made from the program. None of it is part of a normal build.
#   disc_maker   the web page that makes disc images from a retail copy
#   demo_cdi     the demo for a CD-R, with DC_DEMO_INSTALLER. The web page makes the same from the installer.
set(DC_SOURCE_URL "" CACHE STRING "Address of this version's source code, for the web page")
set(DC_DEMO_INSTALLER "" CACHE FILEPATH "descent3-demo.run of Loki's demo for Linux. See demo_data.py.")
set(RELEASE_DIR "${CMAKE_BINARY_DIR}/release")
add_custom_target(disc_maker
  COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_DIR}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/web/make_page.py" "--source=${DC_SOURCE_URL}"
    "${CMAKE_BINARY_DIR}" "${RELEASE_DIR}/descent3-disc-maker.html"
  COMMENT "Making the disc maker web page"
  USES_TERMINAL
  VERBATIM
)
add_dependencies(disc_maker disc)
add_custom_target(release DEPENDS disc_maker) # what to publish
if(DC_DEMO_INSTALLER)
  set(DEMO_DIR "${CMAKE_BINARY_DIR}/demo")
  add_custom_target(demo_cdi
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/demo_data.py" "${DC_DEMO_INSTALLER}" "${DEMO_DIR}/data"
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/make_disc.sh" "${CMAKE_BINARY_DIR}" "${DEMO_DIR}/disc" "${DEMO_DIR}/data"
    COMMAND ${CMAKE_COMMAND} -E rename "${DEMO_DIR}/disc/cdr/descent3.cdi" "${DEMO_DIR}/descent3-demo.cdi"
    COMMENT "Making the demo for a CD-R"
    USES_TERMINAL
    VERBATIM
  )
  add_dependencies(demo_cdi disc)
endif()

# See platform.cmake. These options come after the default -Os. A square root is one instruction if it doesn't have
# to report errors.
foreach(TARGET bitmap renderer fix vecmat model physics sndlib libmve libacm)
  if(TARGET ${TARGET})
    target_compile_options(${TARGET} PRIVATE -O2 -fno-math-errno)
  endif()
endforeach()
set_source_files_properties(page_pack.cpp vq_encode.cpp PROPERTIES COMPILE_OPTIONS -O2)
# These take most of the time of a frame outdoors
foreach(FILE render.cpp terrainrender.cpp TerrainSearch.cpp)
  set_source_files_properties(${PROJECT_SOURCE_DIR}/Descent3/${FILE} TARGET_DIRECTORY Descent3 PROPERTIES
    COMPILE_OPTIONS "-O2;-fno-math-errno")
endforeach()
set_source_files_properties(fast_memory.c PROPERTIES COMPILE_OPTIONS
  "-O2;-fno-builtin;-fno-tree-loop-distribute-patterns")

# See DC_NO_EXCEPTIONS in platform.cmake. These read or write saved games and pilots, where a failure must not end the
# program, or otherwise catch exceptions.
foreach(TARGET cfile bitmap ddio stream_audio dreamcast_platform)
  target_compile_options(${TARGET} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${DC_EXCEPTIONS}>")
endforeach()
foreach(FILE demofile descent gamesave Inventory levelgoal LoadLevel loadstate matcen newui_filedlg
    OsirisLoadandBind pilot pilot_class sdlmain)
  set_property(
    SOURCE "${PROJECT_SOURCE_DIR}/Descent3/${FILE}.cpp"
    TARGET_DIRECTORY Descent3
    APPEND PROPERTY COMPILE_OPTIONS ${DC_EXCEPTIONS}
  )
endforeach()
set_property(
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/read_bytes.cpp"
  TARGET_DIRECTORY Descent3
  APPEND PROPERTY COMPILE_OPTIONS ${DC_EXCEPTIONS}
)
