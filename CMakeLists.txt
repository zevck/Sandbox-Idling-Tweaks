cmake_minimum_required(VERSION 3.21)

project(
    SandboxIdlingTweaks
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build CommonLibSSE-NG as a subdirectory (skip its unit tests) and pull in its plugin helper.
set(BUILD_TESTS OFF CACHE BOOL "Disable CommonLibSSE-NG tests" FORCE)
add_subdirectory(lib/commonlibsse-ng)
include(${CMAKE_CURRENT_SOURCE_DIR}/lib/commonlibsse-ng/cmake/CommonLibSSE.cmake)

# add_commonlibsse_plugin auto-generates SKSEPluginInfo and, with USE_ADDRESS_LIBRARY, declares
# Address-Library version independence -> one DLL for SE / AE / VR.
add_commonlibsse_plugin(${PROJECT_NAME}
    AUTHOR "Zdevick"
    USE_ADDRESS_LIBRARY
    SOURCES
        src/PCH.h
        src/plugin.cpp
        src/Hooks.h
        src/Hooks.cpp
        src/Config.h
        src/Config.cpp
)

target_include_directories(${PROJECT_NAME} PRIVATE src)
target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)

# Microsoft Detours: auto-disassembles the prologue, so one inline hook works across the
# differing SE / AE / VR function prologues (no manual trampoline length).
find_path(DETOURS_INCLUDE_DIRS "detours/detours.h")
find_library(DETOURS_LIBRARY detours REQUIRED)
target_include_directories(${PROJECT_NAME} PRIVATE ${DETOURS_INCLUDE_DIRS})
target_link_libraries(${PROJECT_NAME} PRIVATE ${DETOURS_LIBRARY})

# SimpleIni (header-only) for the user-editable config.
find_path(SIMPLEINI_INCLUDE_DIRS "SimpleIni.h")
target_include_directories(${PROJECT_NAME} PRIVATE ${SIMPLEINI_INCLUDE_DIRS})

if(MSVC)
    # /Zc:preprocessor for CommonLibSSE-NG's STATIC_ASSERT_SIZE macros; /Zi + /DEBUG emit a .pdb
    # even in Release (crash-log symbolication); /OPT:REF,ICF restore release opts /DEBUG disables.
    target_compile_options(${PROJECT_NAME} PRIVATE /Zc:preprocessor /EHsc /permissive- /utf-8 /Zi)
    target_link_options(${PROJECT_NAME} PRIVATE /DEBUG /OPT:REF /OPT:ICF)
endif()

# Optional: set -DSIT_OUTPUT_DIR=<mod folder> to auto-deploy the built DLL + PDB post-build.
# (The INI is intentionally NOT copied -- it's user-tuned in the deployed location.)
if(DEFINED SIT_OUTPUT_DIR)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SIT_OUTPUT_DIR}/SKSE/Plugins"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${PROJECT_NAME}>" "$<TARGET_PDB_FILE:${PROJECT_NAME}>" "${SIT_OUTPUT_DIR}/SKSE/Plugins/"
        VERBATIM)
endif()
