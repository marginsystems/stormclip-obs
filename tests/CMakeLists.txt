# The plugin's logic that needs no OBS, built and run on its own:
#   cmake -S tests -B build_tests && cmake --build build_tests && ctest --test-dir build_tests --output-on-failure
cmake_minimum_required(VERSION 3.28)

project(stormclip-tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

enable_testing()

add_executable(preset-test preset-test.cpp ../src/preset.cpp)
target_include_directories(preset-test PRIVATE ../src)
add_test(NAME preset COMMAND preset-test)

add_executable(api-model-test api-model-test.cpp ../src/api-model.cpp)
target_include_directories(api-model-test PRIVATE ../src)
add_test(NAME api-model COMMAND api-model-test)

add_executable(clean-audio-test clean-audio-test.cpp ../src/clean-audio.cpp)
target_include_directories(clean-audio-test PRIVATE ../src)
add_test(NAME clean-audio COMMAND clean-audio-test)

add_executable(scene-layout-test scene-layout-test.cpp ../src/scene-layout.cpp)
target_include_directories(scene-layout-test PRIVATE ../src)
add_test(NAME scene-layout COMMAND scene-layout-test)

add_executable(clean-video-test clean-video-test.cpp ../src/clean-video.cpp ../src/scene-layout.cpp)
target_include_directories(clean-video-test PRIVATE ../src)
add_test(NAME clean-video COMMAND clean-video-test)
