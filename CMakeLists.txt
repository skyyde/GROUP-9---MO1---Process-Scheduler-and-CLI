cmake_minimum_required(VERSION 3.16)
project(CSOPESY_MO1 LANGUAGES CXX)

# Pin C++17: newer compilers default to C++20, where the u8"" banner strings
# become char8_t and no longer compile.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build Kyla's Phase 1 and 2 modules. Add the other modules as they are completed.
find_package(Threads REQUIRED)
# Process_Kyla.cpp calls the MO2 memory manager, so both live in one library.
add_library(phase2_Kyla src/Process_Kyla.cpp src/MemoryManager_Nicos.cpp)
target_include_directories(phase2_Kyla PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(phase2_Kyla PUBLIC cxx_std_17)
set_target_properties(phase2_Kyla PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(phase2_Kyla PUBLIC Threads::Threads)

add_library(phase1_Kyla src/Config_Kyla.cpp src/Console_Kyla.cpp
    src/TerminalView_Kyla.cpp src/UtilizationReport_Kyla.cpp src/Report_Ced.cpp)
target_link_libraries(phase1_Kyla PUBLIC phase2_Kyla)
target_include_directories(phase1_Kyla PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(phase1_Kyla PUBLIC cxx_std_17)
set_target_properties(phase1_Kyla PROPERTIES CXX_EXTENSIONS OFF)

add_library(phase3_Enrique src/Instruction_Enrique.cpp)
target_link_libraries(phase3_Enrique PUBLIC phase2_Kyla)
target_include_directories(phase3_Enrique PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(phase3_Enrique PUBLIC cxx_std_17)
set_target_properties(phase3_Enrique PROPERTIES CXX_EXTENSIONS OFF)

add_library(phase4_Enrique src/Scheduler_Enrique.cpp src/AutoGenerator_Nicos.cpp)
target_link_libraries(phase4_Enrique PUBLIC phase3_Enrique phase1_Kyla)
target_compile_features(phase4_Enrique PUBLIC cxx_std_17)
set_target_properties(phase4_Enrique PROPERTIES CXX_EXTENSIONS OFF)

add_executable(csopesy src/main_Kyla.cpp)
set_property(TARGET csopesy PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
target_link_libraries(csopesy PRIVATE phase1_Kyla phase4_Enrique)

enable_testing()
add_executable(phase34_tests src/tests/Phase34Tests_Enrique.cpp)
target_link_libraries(phase34_tests PRIVATE phase4_Enrique)
target_compile_definitions(phase34_tests PRIVATE PROGRAM_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs")
add_test(NAME phase34_tests COMMAND phase34_tests)

add_executable(report_ced_tests src/tests/Report_CedTests.cpp)
target_link_libraries(report_ced_tests PRIVATE phase4_Enrique)
add_test(NAME report_ced_tests COMMAND report_ced_tests)

add_executable(phase8_ced_tests src/tests/Phase8_CedTests.cpp)
target_link_libraries(phase8_ced_tests PRIVATE phase4_Enrique)
add_test(NAME phase8_ced_tests COMMAND phase8_ced_tests)

# MO2: demand paging, backing store, READ/WRITE, access violations, process-smi, vmstat.
add_executable(mo2_kyla_tests src/tests/MO2_KylaTests.cpp)
target_link_libraries(mo2_kyla_tests PRIVATE phase4_Enrique)
add_test(NAME mo2_kyla_tests COMMAND mo2_kyla_tests)

add_executable(mo2_enrique_tests src/tests/MO2_EnriqueTests.cpp)
target_link_libraries(mo2_enrique_tests PRIVATE phase4_Enrique)
add_test(NAME mo2_enrique_tests COMMAND mo2_enrique_tests)

foreach(target phase1_Kyla phase2_Kyla phase3_Enrique phase4_Enrique csopesy phase34_tests mo2_kyla_tests mo2_enrique_tests)
    if(TARGET ${target})
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endif()
endforeach()
