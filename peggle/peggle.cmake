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
)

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

# The binary's RUNPATH is $ORIGIN, but on Linux the SDK only copies the GPU
# plugin next to it. Copy the runtime too so it starts without LD_LIBRARY_PATH.
if(UNIX AND NOT APPLE)
    add_custom_command(TARGET peggle POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:rex::runtime> $<TARGET_FILE_DIR:peggle>
        VERBATIM)
endif()
