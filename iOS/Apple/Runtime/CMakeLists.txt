set(guards ${CMAKE_CURRENT_BINARY_DIR}/Boundaries.cpp)
add_custom_command(OUTPUT ${guards} ${CMAKE_CURRENT_BINARY_DIR}/Metadata.inc ${CMAKE_CURRENT_BINARY_DIR}/Objects.inc ${CMAKE_CURRENT_BINARY_DIR}/Syscalls.inc
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/boundaries.py ${data}/Guards.cpp ${guards}
    DEPENDS ${runtime}/src/fs.cpp ${runtime}/src/imports.cpp boundaries.py ${data}/Guards.cpp VERBATIM)
set(spu_port ${CMAKE_CURRENT_BINARY_DIR}/spu-port)
set(spu_inputs spu.cpp spurs.cpp spurs_sync.cpp spurs.h)
set(spu_sources spu.cpp spurs.cpp spurs_sync.cpp)
list(TRANSFORM spu_sources PREPEND "${spu_port}/")
set(spu_outputs ${spu_sources} ${spu_port}/spurs.h)
list(TRANSFORM spu_inputs PREPEND "${runtime}/src/")
add_custom_command(OUTPUT ${spu_outputs}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/port_spu.py ${runtime}/src ${spu_port}
    DEPENDS port_spu.py SpuMac.patch ${spu_inputs} VERBATIM)
# Both targets exercise the same scheduler, guest memory and event queues.
add_library(runtime_core OBJECT EXCLUDE_FROM_ALL GuestMemory.cpp Kernel.cpp SpuHost.cpp
    TaskExecution.cpp ${CMAKE_CURRENT_BINARY_DIR}/Objects.inc
    ${CMAKE_CURRENT_BINARY_DIR}/Syscalls.inc ${spu_outputs} ../Translation/GuestTime.cpp)
set(startup_sources Main.cpp Checks.cpp Threads.cpp Files.cpp Services.cpp Graphics.cpp Callbacks.cpp
    ${guards} ${runtime}/game/game_module.cpp $<TARGET_OBJECTS:workers> $<TARGET_OBJECTS:translated>)
set(mvk ${root}/build/deps/MoltenVK/MoltenVK)
if(IOS)
    add_library(startup STATIC ${startup_sources})
    add_subdirectory(../RSX rsx)
    target_link_libraries(startup PRIVATE runtime_core k2x_rsx)
else()
    add_executable(startup EXCLUDE_FROM_ALL ${startup_sources})
    target_link_libraries(startup PRIVATE runtime_core ${root}/build/rsx/libk2x_rsx.a
        ${mvk}/dynamic/dylib/macOS/libMoltenVK.dylib "-framework AppKit" "-framework QuartzCore")
    target_link_options(startup PRIVATE -Wl,-no_compact_unwind -Wl,-stack_size,0x4000000)
endif()
if(K2X_DISC_ONLY)
    enable_language(ASM)
    target_compile_definitions(startup PRIVATE K2X_DISC_ONLY)
    target_sources(startup PRIVATE ${data}/Font.cpp DiscProfile.cpp
        ${data}/savedata.cpp ${data}/save_store.cpp ${data}/storage.cpp
        ${data}/audio.cpp ${data}/audio_out.cpp ${data}/jump.cpp
        ${data}/codecs.cpp ${data}/h264.cpp ${data}/ac3.cpp ${data}/decoders.cpp ${data}/LibcHeap.cpp
        ${data}/trophy.cpp ${data}/fiber.cpp ${data}/switch.S)
    target_link_libraries(startup PRIVATE "-framework CoreText" "-framework CoreGraphics"
        "-framework AudioToolbox" "-framework CoreAudio"
        "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo")
endif()
target_include_directories(startup PRIVATE ${root}/Apple/RSX ${mvk}/include)

add_executable(scheduler_check EXCLUDE_FROM_ALL SchedulerChecks.cpp)
target_link_libraries(scheduler_check PRIVATE runtime_core)
foreach(target runtime_core startup scheduler_check)
    target_compile_definitions(${target} PRIVATE KZ_GAME_DLL)
    target_include_directories(${target} BEFORE PRIVATE ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_BINARY_DIR}/ordered ${data} ${spu_port})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${runtime}/src)
    target_compile_options(${target} PRIVATE -frounding-math)
endforeach()
