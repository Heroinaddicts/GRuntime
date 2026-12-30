cmake_minimum_required(VERSION 3.21)
project(RuntimeAnimationSamplingChecks LANGUAGES CXX)
enable_testing()

add_executable(RuntimeAnimationSamplingChecks
    AnimationSamplingChecks.cpp ../AnimationResources.cpp ../AnimationSampling.cpp
    ../AnimationMotion.cpp ../HumanRetarget.cpp)
target_include_directories(RuntimeAnimationSamplingChecks PRIVATE .. ../.. ../../Api)
target_compile_features(RuntimeAnimationSamplingChecks PRIVATE cxx_std_20)
target_compile_options(RuntimeAnimationSamplingChecks PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
add_test(NAME Runtime.AnimationSampling COMMAND RuntimeAnimationSamplingChecks)
