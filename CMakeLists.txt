cmake_minimum_required(VERSION 3.16)
project(pim_move_sim LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(pim-move-sim
    src/Main.cpp src/Processor.cpp src/Trace.cpp src/Cache.cpp
    src/Config.cpp src/DDR4.cpp src/StatType.cpp)
target_include_directories(pim-move-sim PRIVATE src)
target_compile_definitions(pim-move-sim PRIVATE RAMULATOR)
# Model invariants must remain enabled in Release builds.
target_compile_options(pim-move-sim PRIVATE -UNDEBUG)

option(PIMSYS_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)
if(PIMSYS_SANITIZERS)
    target_compile_options(pim-move-sim PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(pim-move-sim PRIVATE -fsanitize=address,undefined)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(verification_options)
    if(PIMSYS_SANITIZERS)
        list(APPEND verification_options --small)
    endif()
    add_test(NAME cpu_data_movement
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify.py
                $<TARGET_FILE:pim-move-sim> ${CMAKE_CURRENT_BINARY_DIR}/verification ${verification_options})
    set_tests_properties(cpu_data_movement PROPERTIES TIMEOUT 180)
    if(PIMSYS_SANITIZERS)
        # These tests check memory access and undefined behavior, not leak accounting.
        set_tests_properties(cpu_data_movement PROPERTIES
            ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0;UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endif()
