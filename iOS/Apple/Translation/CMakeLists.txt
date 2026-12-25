cmake_minimum_required(VERSION 3.25)
project(K2XiOSRuntime CXX)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(root ../.. ABSOLUTE)
set(runtime ${root}/upstream/runtime)
set(data ${CMAKE_BINARY_DIR}/..)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(K2X_DISC_ONLY ON)
add_custom_command(OUTPUT ${data}/Guards.cpp
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/guards.py ${data}/Guards.cpp --no-hooks
    DEPENDS guards.py ${runtime}/include/kz/ppu_context.h ${runtime}/include/kz/spu_context.h
            ${root}/upstream/tools/ppurecomp/hooks.txt VERBATIM)
include_directories(${root}/Apple/Compat ${root}/build/overlay ${runtime}/include/kz ${runtime}/include)
include_directories(SYSTEM ${root}/build/deps/simde)
add_compile_options(-fdeclspec -Wno-ignored-attributes -Wno-duplicate-decl-specifier -ffp-contract=off -fno-strict-aliasing)
file(GLOB ppu ${data}/ppu/*.cpp)
file(GLOB spu ${data}/spu/*.cpp)
add_library(translated OBJECT ${ppu})
target_compile_definitions(translated PRIVATE KZ_GAME_DLL)
target_precompile_headers(translated PRIVATE ${data}/ppu/ppu_funcs.h)
add_library(workers OBJECT ${spu})
target_compile_definitions(workers PRIVATE KZ_GAME_DLL)
target_compile_options(workers PRIVATE -frounding-math)
target_precompile_headers(workers PRIVATE <kz/spu_ops.h>)
if(IOS)
    # Keep compilation of the large generated guest functions manageable.
    target_compile_options(translated PRIVATE $<$<CONFIG:Release>:-O1>)
    target_compile_options(workers PRIVATE $<IF:$<CONFIG:Release>,-O2,-O1>)
endif()
# A job consumer reads the 16-bit next index before the worker entries.
# ARM64 can otherwise observe a later index with stale worker entries.
# Keep unaligned guest addresses valid by fencing after the ordinary load.
set(ppu_header ${runtime}/include/kz/ppu_ops.h)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ppu_header})
file(READ ${ppu_header} original)
string(REPLACE "return bs((u16)*(volatile u16*)p);"
    "u16 v = *(volatile u16*)p; __atomic_thread_fence(__ATOMIC_ACQUIRE); return bs(v);"
    ordered "${original}")
if(ordered STREQUAL original)
    message(FATAL_ERROR "Review ARM64 job handover loads for this upstream revision")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/ordered/kz/ppu_ops.h CONTENT "@ordered@" @ONLY)
target_include_directories(translated BEFORE PRIVATE ${CMAKE_BINARY_DIR}/ordered)
add_subdirectory(../Runtime startup)
