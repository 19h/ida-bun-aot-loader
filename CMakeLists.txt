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
add_library(bun_aot MODULE src/loader.cpp)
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
