include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/../Tools/GameSproutTracy.cmake")

# Public SDK only: expose Api/ and an independently built library. Consumers
# must not add the Runtime implementation as a subdirectory to access its API.
if(NOT TARGET GRuntime::GRuntimeApi)
    add_library(GRuntimeApi INTERFACE)
    add_library(GRuntime::GRuntimeApi ALIAS GRuntimeApi)
    target_compile_features(GRuntimeApi INTERFACE cxx_std_20)
    target_compile_options(GRuntimeApi INTERFACE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
    target_include_directories(GRuntimeApi INTERFACE
        "${CMAKE_CURRENT_LIST_DIR}/Api"
    )
    # The header-only Export helper uses the platform dynamic loader.
    target_link_libraries(GRuntimeApi INTERFACE ${CMAKE_DL_LIBS})
endif()

if(NOT TARGET GRuntime::GRuntime)
    add_library(GRuntime::GRuntime SHARED IMPORTED GLOBAL)
    get_filename_component(gruntime_binary_directory
        "${CMAKE_CURRENT_LIST_DIR}/../../Bin" ABSOLUTE)
    set(GRUNTIME_BINARY_DIRECTORY "${gruntime_binary_directory}" CACHE PATH "Directory containing the Runtime SDK library")
    set(gruntime_binary_directory "${GRUNTIME_BINARY_DIRECTORY}")
    if(WIN32)
        set(gruntime_binary_name "GRuntime${CMAKE_SHARED_LIBRARY_SUFFIX}")
    else()
        set(gruntime_binary_name
            "${CMAKE_SHARED_LIBRARY_PREFIX}GRuntime${CMAKE_SHARED_LIBRARY_SUFFIX}")
    endif()
    set_target_properties(GRuntime::GRuntime PROPERTIES
        IMPORTED_LOCATION "${gruntime_binary_directory}/${gruntime_binary_name}"
        INTERFACE_LINK_LIBRARIES GRuntime::GRuntimeApi
    )
    if(WIN32)
        set_target_properties(GRuntime::GRuntime PROPERTIES
            IMPORTED_IMPLIB
                "${gruntime_binary_directory}/${CMAKE_IMPORT_LIBRARY_PREFIX}GRuntime${CMAKE_IMPORT_LIBRARY_SUFFIX}"
        )
    endif()
endif()

# Packaging is a Runtime SDK responsibility. It does not expose GPU headers or
# backend objects to consumers of GRuntimeApi.
function(GRuntimeDeploy target)
    set(deploy_files "$<TARGET_FILE:GRuntime::GRuntime>")
    set(deploy_dependencies ${deploy_files})
    if(NOT GAMESPROUT_SERVER_ONLY)
        include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../GRHI/GRHI.cmake")
        get_target_property(backend_dependencies GRHI::GRHI GRHI_RUNTIME_DEPENDENCIES)
        list(APPEND deploy_files "$<TARGET_FILE:GRHI::GRHI>" ${backend_dependencies})
        list(APPEND deploy_dependencies "$<TARGET_FILE:GRHI::GRHI>")
        # An in-tree GRHI target stages SDL itself when it finishes building.
        get_target_property(grhi_is_imported GRHI::GRHI IMPORTED)
        if(grhi_is_imported)
            list(APPEND deploy_dependencies ${backend_dependencies})
        endif()
    endif()
    if(GAMESPROUT_ENABLE_TRACY)
        GameSproutRequireTracyClient()
        get_target_property(tracy_license Tracy::TracyClient GAMESPROUT_TRACY_LICENSE)
        list(APPEND deploy_files "$<TARGET_FILE:Tracy::TracyClient>" "${tracy_license}")
        list(APPEND deploy_dependencies "$<TARGET_FILE:Tracy::TracyClient>" "${tracy_license}")
    endif()
    add_custom_target(${target}DeployRuntime
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            ${deploy_files} "$<TARGET_FILE_DIR:${target}>"
        DEPENDS ${deploy_dependencies}
        COMMENT "Deploying Runtime SDK and its private dependencies"
        VERBATIM)
    add_dependencies(${target} ${target}DeployRuntime)
endfunction()
