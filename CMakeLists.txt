cmake_minimum_required(VERSION 3.21)

include("${CMAKE_CURRENT_LIST_DIR}/../Foundation/ParallelBuild.cmake")

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(GRuntime VERSION 0.1 LANGUAGES CXX)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    include("${CMAKE_CURRENT_LIST_DIR}/../Tools/MsvcDebugOptimization.cmake")
    GameSproutOptimizeMsvcDebugFlags("${CMAKE_CXX_FLAGS_DEBUG}" CMAKE_CXX_FLAGS_DEBUG)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(GAMESPROUT_SERVER_ONLY "Build the shared Runtime without a graphics backend" OFF)
option(GRUNTIME_STATIC "Link Runtime into the target Player" OFF)
set(GRUNTIME_SKIN_WORKERS "AUTO" CACHE STRING "Skin bounds worker threads: AUTO, 0, 2 or 4")
set_property(CACHE GRUNTIME_SKIN_WORKERS PROPERTY STRINGS AUTO 0 2 4)
if(NOT GRUNTIME_SKIN_WORKERS MATCHES "^(AUTO|0|2|4)$")
    message(FATAL_ERROR "GRUNTIME_SKIN_WORKERS must be AUTO, 0, 2 or 4")
endif()
if(GAMESPROUT_SERVER_ONLY AND NOT GAMESPROUT_SDK_DIRECTORY)
    # A standalone server build must not replace the desktop SDK.
    set(GAMESPROUT_SDK_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/sdk")
endif()
# Mobile static builds supply their own engine output and in-tree GRHI.
if(NOT (GRUNTIME_STATIC AND GRUNTIME_OUTPUT_DIRECTORY AND GAMESPROUT_GRHI_STATIC))
    include("${CMAKE_CURRENT_LIST_DIR}/../Tools/GameSproutSDKDirectories.cmake")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../GRHI/GRHI.cmake")

# Automatically include new runtime sources and preserve their on-disk layout.
file(GLOB_RECURSE gruntime_files CONFIGURE_DEPENDS
    LIST_DIRECTORIES false
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.hxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.inl"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cmake"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.py"
)
list(FILTER gruntime_files EXCLUDE REGEX
    "/(build|Build|cmake-build-[^/]+|CMakeFiles|[^/]+_autogen|Tests|ThirdParty)/")
list(SORT gruntime_files)

# The generator assembles shader sources separately. Keep Visual Studio from
# treating shader fragments as standalone FXCompile inputs.
set(runtime_shader_sources ${gruntime_files})
list(FILTER runtime_shader_sources INCLUDE REGEX "[.]hlsl$")
set_source_files_properties(${runtime_shader_sources} PROPERTIES HEADER_FILE_ONLY TRUE)

if(GAMESPROUT_SERVER_ONLY AND GRUNTIME_STATIC)
    message(FATAL_ERROR "GAMESPROUT_SERVER_ONLY requires a shared GRuntime")
endif()
if(GRUNTIME_STATIC)
    add_library(GRuntime STATIC ${gruntime_files})
    target_compile_definitions(GRuntime PUBLIC GRUNTIME_STATIC_LINK)
else()
    add_library(GRuntime SHARED ${gruntime_files})
endif()
add_library(GRuntime::GRuntime ALIAS GRuntime)
if(NOT GRUNTIME_SKIN_WORKERS STREQUAL "AUTO")
    target_compile_definitions(GRuntime PRIVATE
        GRUNTIME_SKIN_WORKERS=${GRUNTIME_SKIN_WORKERS})
endif()

# This entry defines the public API target. The real library alias above keeps
# it from creating an imported binary target inside the implementation project.
include("${CMAKE_CURRENT_SOURCE_DIR}/GRuntime.cmake")
GameSproutEnableTracy(GRuntime)
target_link_libraries(GRuntime PUBLIC
    GRuntime::GRuntimeApi
)
target_link_libraries(GRuntime PRIVATE GRHI::GRHIApi)
if(GAMESPROUT_SERVER_ONLY)
    target_compile_definitions(GRuntime PRIVATE GAMESPROUT_SERVER_ONLY=1)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Catch accidental backend imports here, rather than at dlopen(RTLD_NOW).
        target_link_options(GRuntime PRIVATE "LINKER:-z,defs")
    endif()
elseif(GAMESPROUT_GRHI_STATIC)
    target_link_libraries(GRuntime PRIVATE GRHI::GRHI)
endif()
find_package(Threads REQUIRED)
target_link_libraries(GRuntime PRIVATE Threads::Threads)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../GPhysics" "${CMAKE_CURRENT_BINARY_DIR}/GPhysics")
target_link_libraries(GRuntime PRIVATE GPhysics::GPhysics)
include("${CMAKE_CURRENT_LIST_DIR}/../ObjectDocument/ObjectDocument.cmake")
target_link_libraries(GRuntime PRIVATE ObjectDocument::ObjectDocument)
target_include_directories(GRuntime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_compile_definitions(GRuntime PRIVATE GRUNTIME_EXPORTS)

# Keep Debug symbols and assertions while optimizing the Runtime frame loop.
if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "^(AppleClang|Clang|GNU)$")
    target_compile_options(GRuntime PRIVATE "$<$<CONFIG:Debug>:-O2>")
endif()

# The generator expression prevents Xcode and other multi-config generators
# from adding Debug/Release directories below the selected SDK directory.
set(gruntime_output "$<1:${GRUNTIME_OUTPUT_DIRECTORY}>")
set_target_properties(GRuntime PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    WINDOWS_EXPORT_ALL_SYMBOLS ON
    DEBUG_POSTFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${gruntime_output}"
    LIBRARY_OUTPUT_DIRECTORY "${gruntime_output}"
    ARCHIVE_OUTPUT_DIRECTORY "${gruntime_output}"
    PDB_OUTPUT_DIRECTORY "${gruntime_output}"
    COMPILE_PDB_OUTPUT_DIRECTORY "${gruntime_output}"
    MACOSX_RPATH ON
    XCODE_GENERATE_SCHEME TRUE
)
if(WIN32)
    set_target_properties(GRuntime PROPERTIES PREFIX "")
elseif(APPLE)
    set_target_properties(GRuntime PROPERTIES
        BUILD_WITH_INSTALL_RPATH TRUE
        INSTALL_RPATH "@loader_path"
    )
elseif(UNIX)
    set_target_properties(GRuntime PROPERTIES
        BUILD_WITH_INSTALL_RPATH TRUE
        INSTALL_RPATH "$ORIGIN"
    )
endif()

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${gruntime_files})

# Normal builds consume the checked-in cross-platform shader bytes. Regeneration is explicit/offline.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    # ShaderTools belongs to the target platform's distribution. The explicit
    # regeneration command itself must run on the build host.
    set(GRUNTIME_HOST_SHADERCROSS "" CACHE FILEPATH "Host shadercross executable for offline Runtime shader generation")
    set(gruntime_shadercross "${GRUNTIME_HOST_SHADERCROSS}")
    if(NOT gruntime_shadercross)
        if(GAMESPROUT_SHADER_TOOLS_ROOT)
            set(gruntime_shader_tools "${GAMESPROUT_SHADER_TOOLS_ROOT}")
        elseif(GAMESPROUT_PLATFORM_DIRECTORY)
            set(gruntime_shader_tools "${GAMESPROUT_PLATFORM_DIRECTORY}/ShaderTools")
        endif()
        if(gruntime_shader_tools)
            set(gruntime_shadercross "${gruntime_shader_tools}/bin/shadercross${CMAKE_EXECUTABLE_SUFFIX}")
        endif()
    endif()
    if(gruntime_shadercross)
        add_custom_target(RuntimeGenerateShaders
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/Renderer/Shaders/GenerateShaders.py"
                --shadercross "${gruntime_shadercross}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM)
    endif()
endif()

option(GRUNTIME_BUILD_TESTS "Build Runtime API and coordinate checks" OFF)
if(GRUNTIME_BUILD_TESTS)
    enable_testing()
    add_subdirectory(Tests)
endif()

# Keep standalone Runtime SDK outputs self-contained for shell and GPU tests.
GameSproutStageTracy(GRuntime)
if(NOT GAMESPROUT_SERVER_ONLY AND NOT GRUNTIME_STATIC AND NOT GAMESPROUT_GRHI_STATIC)
    get_target_property(runtime_backend_dependencies GRHI::GRHI GRHI_RUNTIME_DEPENDENCIES)
    add_custom_command(TARGET GRuntime POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:GRHI::GRHI>" ${runtime_backend_dependencies} "$<TARGET_FILE_DIR:GRuntime>"
        VERBATIM)
endif()
