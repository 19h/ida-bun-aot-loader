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

add_library(aot_image STATIC
    src/analysis.cpp
    src/annotations.cpp
    src/aot_image.cpp
    src/argument_use.cpp
    src/arm64.cpp
    src/builtins.cpp
    src/character_class.cpp
    src/class_places.cpp
    src/code_parts.cpp
    src/code_walk.cpp
    src/compared_texts.cpp
    src/constants.cpp
    src/control_flow.cpp
    src/engine.cpp
    src/engine_instance.cpp
    src/fault_sites.cpp
    src/find_image.cpp
    src/function_names.cpp
    src/function_texts.cpp
    src/function_walk.cpp
    src/functions.cpp
    src/instance.cpp
    src/method_table.cpp
    src/modules.cpp
    src/numbers.cpp
    src/object_types.cpp
    src/objects.cpp
    src/operation_data.cpp
    src/options.cpp
    src/packed_numbers.cpp
    src/parameters.cpp
    src/prefix_code.cpp
    src/pseudocode.cpp
    src/reference_comments.cpp
    src/reference_names.cpp
    src/references.cpp
    src/regexp_routines.cpp
    src/regexp_uses.cpp
    src/regexps.cpp
    src/register_effects.cpp
    src/register_use.cpp
    src/runtime_maps.cpp
    src/section_notes.cpp
    src/shared_code.cpp
    src/shared_reader.cpp
    src/side_table_reader.cpp
    src/side_tables.cpp
    src/source_positions.cpp
    src/source_text.cpp
    src/stub_effects.cpp
    src/stub_prototypes.cpp
    src/stub_recognition.cpp
    src/stub_tables.cpp
    src/stub_trace.cpp
    src/support.cpp
    src/suspensions.cpp
    src/types.cpp
    src/x86.cpp
)
target_include_directories(aot_image PUBLIC src)
target_compile_options(aot_image PRIVATE ${warnings})
find_package(Threads REQUIRED)
target_link_libraries(aot_image PUBLIC Threads::Threads)

# Not ida_add_loader() and ida_add_plugin(): these write into the IDA installation while building.
add_library(bun_aot MODULE src/database.cpp src/database_types.cpp src/decompiler.cpp src/loader.cpp)
target_link_libraries(bun_aot PRIVATE aot_image idasdk::loader)
add_library(bun_aot_hexrays MODULE src/hexrays_plugin.cpp)
target_link_libraries(bun_aot_hexrays PRIVATE idasdk::plugin)
foreach(module bun_aot bun_aot_hexrays)
    set_target_properties(${module} PROPERTIES PREFIX "" SUFFIX "${IDA_DLLEXT}")
    if(NOT MSVC)
        target_compile_options(${module} PRIVATE -Wno-deprecated-declarations)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Otherwise a missing source file only shows when IDA refuses the module.
        target_link_options(${module} PRIVATE -Wl,-z,defs)
    endif()
endforeach()

add_executable(aot_dump tools/aot_dump.cpp)
target_link_libraries(aot_dump PRIVATE aot_image)
target_compile_options(aot_dump PRIVATE ${warnings})

# IDA looks for them in these subdirectories of its user directory.
install(TARGETS bun_aot LIBRARY DESTINATION loaders)
install(TARGETS bun_aot_hexrays LIBRARY DESTINATION plugins)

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
        foreach(example texts loop direct)
            add_test(NAME ${example} COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures.py" ${example}
                "$<TARGET_FILE:aot_dump>" "$<TARGET_FILE:bun_aot>" "$<TARGET_FILE:bun_aot_hexrays>"
                "${BUNAOT_TEST_IDAT}" ${BUNAOT_TEST_BUN})
            set_tests_properties(${example} PROPERTIES TIMEOUT 240)
        endforeach()
        add_test(NAME formats COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/formats.py"
            "$<TARGET_FILE:aot_dump>" "$<TARGET_FILE:bun_aot>" "${BUNAOT_TEST_IDAT}" ${BUNAOT_TEST_BUN})
        set_tests_properties(formats PROPERTIES TIMEOUT 240)
    endif()
endif()
