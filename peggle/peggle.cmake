# Shared build setup for the game variants in base/ and tu3/. Each variant
# directory holds its own manifest, codegen fixes and generated code, since a
# recompiled binary only runs the exact executable it was generated from.
# PEGGLE_VARIANT (base or tu3) selects the hook addresses in src/variant.h.

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_SOURCE_DIR}/generated/rexglue.cmake)

set(PEGGLE_SRC ${CMAKE_CURRENT_LIST_DIR}/src)
set(PEGGLE_SOURCES
    ${PEGGLE_SRC}/main.cpp
    ${PEGGLE_SRC}/usbcam_stubs.cpp
    ${PEGGLE_SRC}/live_stubs.cpp
    ${PEGGLE_SRC}/cheats.cpp
    ${PEGGLE_SRC}/content.cpp
    ${PEGGLE_SRC}/game_log.cpp
    ${PEGGLE_SRC}/menu.cpp
    ${PEGGLE_SRC}/profiler.cpp
    ${PEGGLE_SRC}/job_pool.cpp
)

# The native Vulkan renderer (src/native/, ported from RePiGgle2's). Built in,
# it runs in mirror mode (drawing the same frames offscreen next to the SDK)
# unless REPIGGLE_NATIVE_PRESENT=1 at run time puts its frames on screen;
# REPIGGLE_NATIVE_OFF=1 leaves it out entirely. The Pi build needs it.
option(REPIGGLE_NATIVE "Build the native renderer" OFF)
if(REPIGGLE_NATIVE)
    find_package(Vulkan REQUIRED)
    find_program(REPIGGLE_GLSLANG NAMES glslangValidator glslang REQUIRED)
    set(REPIGGLE_SHADER_DIR "${PEGGLE_SRC}/native/shaders")
    set(REPIGGLE_SHADER_OUT "${CMAKE_CURRENT_BINARY_DIR}/native_shaders")
    file(MAKE_DIRECTORY "${REPIGGLE_SHADER_OUT}")
    set(REPIGGLE_SHADER_HEADERS)
    foreach(shader sprite.vert sprite_tex.frag sprite_color.frag sprite_saturate.frag
                   sprite_texalpha.frag
                   sprite_blur16.frag sprite_gauss13.frag present.vert present.frag)
        string(REPLACE "." "_" shader_id "${shader}")
        set(header "${REPIGGLE_SHADER_OUT}/${shader_id}.h")
        add_custom_command(
            OUTPUT "${header}"
            COMMAND "${REPIGGLE_GLSLANG}" -V --target-env vulkan1.1
                    --vn "spv_${shader_id}" -o "${header}" "${REPIGGLE_SHADER_DIR}/${shader}"
            DEPENDS "${REPIGGLE_SHADER_DIR}/${shader}" "${REPIGGLE_SHADER_DIR}/push.glsl"
            COMMENT "Compiling shader ${shader}"
            VERBATIM)
        list(APPEND REPIGGLE_SHADER_HEADERS "${header}")
    endforeach()
    list(APPEND PEGGLE_SOURCES
        ${PEGGLE_SRC}/native/native_renderer.cpp
        ${PEGGLE_SRC}/native/native_hooks.cpp
        ${PEGGLE_SRC}/native/native_present.cpp
        ${REPIGGLE_SHADER_HEADERS})
endif()

if(WIN32)
    add_executable(peggle WIN32 ${PEGGLE_SOURCES})
else()
    add_executable(peggle ${PEGGLE_SOURCES})
endif()

if(PEGGLE_VARIANT STREQUAL "tu3")
    target_compile_definitions(peggle PRIVATE PEGGLE_TU3=1)
elseif(PEGGLE_VARIANT STREQUAL "base")
    target_compile_definitions(peggle PRIVATE PEGGLE_TU3=0)
else()
    message(FATAL_ERROR "PEGGLE_VARIANT must be base or tu3, not '${PEGGLE_VARIANT}'")
endif()
target_include_directories(peggle PRIVATE ${PEGGLE_SRC})

# Short commit id for the telemetry HUD's Build= field.
execute_process(COMMAND git rev-parse --short HEAD
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                OUTPUT_VARIABLE PEGGLE_BUILD_SHA OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
if(PEGGLE_BUILD_SHA)
    target_compile_definitions(peggle PRIVATE REPIGGLE_BUILD_SHA="${PEGGLE_BUILD_SHA}")
endif()

rexglue_setup_target(peggle GPU_PLUGINS xenos)

if(REPIGGLE_NATIVE)
    target_compile_definitions(peggle PRIVATE REPIGGLE_NATIVE=1)
    target_include_directories(peggle PRIVATE "${REPIGGLE_SHADER_OUT}" ${PEGGLE_SRC}/native)
    target_link_libraries(peggle PRIVATE Vulkan::Vulkan ${CMAKE_DL_LIBS})
    # native_present.cpp includes the SDK's Vulkan presenter headers, which
    # need renderdoc_app.h.
    if(TARGET rex::renderdoc)
        target_link_libraries(peggle PRIVATE rex::renderdoc)
    endif()
endif()

# The binary's RUNPATH is $ORIGIN, but on Linux the SDK only copies the GPU
# plugin next to it. Copy the runtime too so it starts without LD_LIBRARY_PATH.
if(UNIX AND NOT APPLE)
    add_custom_command(TARGET peggle POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:rex::runtime> $<TARGET_FILE_DIR:peggle>
        VERBATIM)
endif()
