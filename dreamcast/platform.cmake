# Settings for building with KallistiOS. Included by the top level CMakeLists.txt when using the
# KallistiOS toolchain file.

set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

# The addresses of virtual memory, see virtual_memory.h
set(DC_VM_BASE 0x10000000)
add_compile_definitions(VM_BASE=${DC_VM_BASE} VM_SIZE=0x02800000)

# KallistiOS has no shared libraries, so CMake thinks modules aren't supported. The level scripts are built as
# relocatable objects instead, which dl/dlfcn_dreamcast.cpp loads. What a module is to keep, besides what those
# functions need, is given with dc_module_entry_points().
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE)
set(CMAKE_SHARED_MODULE_SUFFIX ".so")
function(dc_module_entry_points MODULE)
  list(TRANSFORM ARGN PREPEND "-u _")
  list(JOIN ARGN " " FLAGS)
  set_property(TARGET ${MODULE} PROPERTY LINK_FLAGS "${FLAGS}")
endfunction()
set(CMAKE_CXX_CREATE_SHARED_MODULE
  "$ENV{KOS_CC_BASE}/bin/$ENV{KOS_CC_PREFIX}-ld -EL -r --gc-sections --force-group-allocation -T ${CMAKE_CURRENT_LIST_DIR}/module.ld <LINK_FLAGS> -o <TARGET> <OBJECTS> --start-group <LINK_LIBRARIES> --end-group"
  "$ENV{KOS_CC_BASE}/bin/$ENV{KOS_CC_PREFIX}-strip --strip-unneeded <TARGET>"
)

# Stands in for the parts of SDL3 the engine uses
add_library(SDL3_dreamcast INTERFACE)
target_include_directories(SDL3_dreamcast INTERFACE "${CMAKE_CURRENT_LIST_DIR}/sdl3")
add_library(SDL3::SDL3 ALIAS SDL3_dreamcast)

include_directories("${CMAKE_CURRENT_LIST_DIR}/include" "${CMAKE_CURRENT_LIST_DIR}/sdl3" "${CMAKE_CURRENT_LIST_DIR}/dl")

# Header only, but its CMake package belongs to the host
find_path(PLOG_INCLUDE_DIR plog/Log.h REQUIRED)
add_library(plog_dreamcast INTERFACE)
target_include_directories(plog_dreamcast SYSTEM INTERFACE "${PLOG_INCLUDE_DIR}")
add_library(plog::plog ALIAS plog_dreamcast)

add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/compat.h>")

# int32_t is long on this target, but the engine relies on it being int, as it is on every other. Changing it here
# makes no difference to C interfaces, as the types are the same size.
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-U__INT32_TYPE__;-D__INT32_TYPE__=int;-U__UINT32_TYPE__;-D__UINT32_TYPE__=unsigned>")

# A constant such as 0.001 has double precision, and turns float maths next to it into slow double maths. Besides, GCC then may
# run fabs or fneg on a float in an odd register while the FPU is in its double mode, which isn't defined: Flycast changes
# another register, and the ship was stuck in the first room.
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-fsingle-precision-constant>")

# CMake always compiles modules as position independent code, which these aren't
set(CMAKE_CXX_COMPILE_OPTIONS_PIC "")
set(CMAKE_SHARED_MODULE_CXX_FLAGS "")
set(CMAKE_SHARED_LIBRARY_CXX_FLAGS "")

# Code takes up a third of memory at -O3. Only what runs for every vertex, sample or collision test is worth the space;
# those directories are listed in dreamcast/CMakeLists.txt.
set(CMAKE_CXX_FLAGS_RELEASE "-Os -DNDEBUG")
set(CMAKE_C_FLAGS_RELEASE "-Os -DNDEBUG")

# The tables for unwinding exceptions take 0.5 MB. Only the code that a catch block can depend on needs them; it is listed
# in dreamcast/CMakeLists.txt. An exception anywhere else ends the program (see sdlmain.cpp), as nothing would catch it.
set(DC_NO_EXCEPTIONS -fno-asynchronous-unwind-tables -fno-unwind-tables $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
set(DC_EXCEPTIONS "-fasynchronous-unwind-tables;-fexceptions")
add_compile_options(${DC_NO_EXCEPTIONS})
