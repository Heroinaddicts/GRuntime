add_executable(RuntimeMorphAnimationChecks "${CMAKE_CURRENT_LIST_DIR}/RuntimeMorphAnimationChecks.cpp")
target_link_libraries(RuntimeMorphAnimationChecks PRIVATE GRuntime::GRuntimeApi)
if(TARGET GRuntime)
    add_dependencies(RuntimeMorphAnimationChecks GRuntime)
endif()
add_test(NAME Runtime.MorphAnimation COMMAND RuntimeMorphAnimationChecks
    "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Runtime.MorphAnimation PROPERTIES TIMEOUT 30)
