cmake_minimum_required(VERSION 3.25)
project(bun_aot_loader LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

# IDASDK can name the SDK or a checkout of its repository, which has the SDK in src/.
if(NOT IDASDK)
    if(NOT DEFINED ENV{IDASDK})
        message(FATAL_ERROR "Set IDASDK to the directory of the IDA SDK (9.3 or newer)")
    endif()
    set(IDASDK "$ENV{IDASDK}")
endif()
cmake_path(ABSOLUTE_PATH IDASDK NORMALIZE)
if(NOT EXISTS "${IDASDK}/include/pro.h" AND EXISTS "${IDASDK}/src/include/pro.h")
    set(IDASDK "${IDASDK}/src")
endif()
find_package(idasdk REQUIRED CONFIG PATHS "${IDASDK}/cmake" "${IDASDK}/src/cmake" NO_DEFAULT_PATH)

if(MSVC)
    set(warnings /W4)
else()
    set(warnings -Wall -Wextra)
endif()

add_library(aot_image STATIC src/aot_image.cpp src/aot_image.hpp src/aot_tables.inc)
target_include_directories(aot_image PUBLIC src)
target_compile_options(aot_image PRIVATE ${warnings})

# Not ida_add_loader(): that writes into the IDA installation while building.
add_library(bun_aot MODULE src/loader.cpp src/literals.cpp)
target_link_libraries(bun_aot PRIVATE aot_image idasdk::loader)
set_target_properties(bun_aot PROPERTIES PREFIX "" SUFFIX "${IDA_DLLEXT}")
if(NOT MSVC)
    target_compile_options(bun_aot PRIVATE -Wno-deprecated-declarations)
endif()

add_executable(aot_dump tools/aot_dump.cpp)
target_link_libraries(aot_dump PRIVATE aot_image)
target_compile_options(aot_dump PRIVATE ${warnings})

# IDA looks for loaders in this subdirectory of its user directory.
install(TARGETS bun_aot LIBRARY DESTINATION loaders)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_constants tests/constants.cpp)
    target_link_libraries(test_constants PRIVATE aot_image)
    target_compile_options(test_constants PRIVATE ${warnings})
    add_test(NAME constants COMMAND test_constants)

    set(BUNAOT_TEST_IDAT "" CACHE FILEPATH "Optional IDA executable for the Bun 1.5.0 integration tests")
    set(BUNAOT_TEST_BUN "bun" CACHE STRING "Bun command for tests, as a CMake list")
    if(BUNAOT_TEST_IDAT)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        foreach(example texts loop)
            add_test(NAME ${example} COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures.py" ${example}
                "$<TARGET_FILE:aot_dump>" "$<TARGET_FILE:bun_aot>" "${BUNAOT_TEST_IDAT}" ${BUNAOT_TEST_BUN})
            set_tests_properties(${example} PROPERTIES TIMEOUT 240)
        endforeach()
    endif()
endif()
