cmake_minimum_required(VERSION 3.25)
project(RSX CXX OBJCXX)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(ROOT ../.. ABSOLUTE)
set(GPU ${ROOT}/upstream/runtime/src/gpu)
set(MVK ${ROOT}/build/deps/MoltenVK/MoltenVK)
set(K2X_RSX_GENERATED "${CMAKE_BINARY_DIR}" CACHE PATH "Prepared RSX sources")
set(B ${K2X_RSX_GENERATED})
add_library(k2x_rsx STATIC ${B}/watch.cpp ${B}/pipeline.cpp ${B}/vk.cpp
    ${B}/state.cpp ${GPU}/surface.cpp ${B}/texture.cpp ${GPU}/transfer.cpp
    ${B}/shader_fp.cpp ${GPU}/shader_vp.cpp ${GPU}/post.cpp)
set(rsx_targets k2x_rsx)
if(NOT IOS)
    target_sources(k2x_rsx PRIVATE MacWindow.mm)
    add_executable(scene Scene.cpp ${B}/Replay.cpp ${ROOT}/upstream/tests/rsx/programs.cpp
        ${ROOT}/upstream/tests/rsx/eval.cpp ${B}/host.cpp)
    list(APPEND rsx_targets scene)
endif()
foreach(target IN LISTS rsx_targets)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${B} ${GPU}
        ${ROOT}/upstream/tests/rsx ${ROOT}/upstream/runtime/src ${ROOT}/upstream/runtime/include ${ROOT}/Apple/Compat ${MVK}/include)
    target_include_directories(${target} SYSTEM PRIVATE ${ROOT}/build/deps/simde)
    target_compile_options(${target} PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/Compat.h
        $<IF:$<CONFIG:Release>,-O2,-O1>
        -fdeclspec -Wno-ignored-attributes -Wno-duplicate-decl-specifier -fno-strict-aliasing)
endforeach()
if(NOT IOS)
    target_link_libraries(k2x_rsx PUBLIC ${MVK}/dynamic/dylib/macOS/libMoltenVK.dylib
        "-framework AppKit" "-framework QuartzCore")
    target_link_libraries(scene PRIVATE k2x_rsx)

    enable_testing()
    add_test(NAME TexturedDepth COMMAND scene)
    add_test(NAME DepthDisabled COMMAND scene --no-depth)
    add_test(NAME FifoFrame COMMAND scene --fifo)
    file(MAKE_DIRECTORY ${B}/fallback)
    add_test(NAME StaticPipeline COMMAND scene WORKING_DIRECTORY ${B}/fallback)
    set_tests_properties(StaticPipeline PROPERTIES ENVIRONMENT "KZ_NO_EDS=1")
    set_source_files_properties(${ROOT}/upstream/tests/rsx/eval.cpp PROPERTIES COMPILE_OPTIONS "-include;simde/x86/f16c.h")
    add_test(NAME HalfRounding COMMAND scene --half)
    add_test(NAME GuestTextureUpdate COMMAND scene --texture-updates)
endif()
