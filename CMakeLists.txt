# Unleashing - Extra Stream Mixer -
cmake_minimum_required(VERSION 3.22)
project(Unleashing VERSION 1.00 LANGUAGES C CXX)   # 版は仕様書の版と揃える

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(UNL_ASAN "Build with AddressSanitizer" OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/utf-8 /W3)
    add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS)
    if(UNL_ASAN)
        add_compile_options(/fsanitize=address)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-ffp-contract=off)
    if(UNL_ASAN)
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

enable_testing()
add_executable(test_core tests/test_core.cpp)
add_test(NAME test_core COMMAND test_core)
add_executable(test_mic_monitor tests/test_mic_monitor.cpp)
add_test(NAME test_mic_monitor COMMAND test_mic_monitor)
