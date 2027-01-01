add_executable(RuntimeJointSolverChecks
    "${CMAKE_CURRENT_LIST_DIR}/RuntimeJointSolverChecks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../Animation/JointSolver.cpp")
target_include_directories(RuntimeJointSolverChecks PRIVATE "${CMAKE_CURRENT_LIST_DIR}/..")
target_link_libraries(RuntimeJointSolverChecks PRIVATE GRuntime::GRuntimeApi)
add_test(NAME Runtime.AffineJointSolver COMMAND RuntimeJointSolverChecks)
set_tests_properties(Runtime.AffineJointSolver PROPERTIES TIMEOUT 60)

add_executable(RuntimeJointChecks "${CMAKE_CURRENT_LIST_DIR}/RuntimeJointChecks.cpp")
target_link_libraries(RuntimeJointChecks PRIVATE GRuntime::GRuntimeApi)
if(TARGET GRuntime)
    add_dependencies(RuntimeJointChecks GRuntime)
endif()
add_test(NAME Runtime.JointAdjustments COMMAND RuntimeJointChecks "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Runtime.JointAdjustments PROPERTIES TIMEOUT 30)
