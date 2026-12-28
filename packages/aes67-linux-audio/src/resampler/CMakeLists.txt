cmake_minimum_required(VERSION 3.20)
project(aes67_resampler LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# The resampler and the loop that steers it, as a library of its own: standard
# C++ and nothing else, so that a program that only wants to go from one clock
# to another does not build the network code. The package links it too.
add_library(aes67_resampler STATIC
    BlockResampler.cpp
    FilterTable.cpp
    RateLoop.cpp
    Resampler.cpp
)
target_include_directories(aes67_resampler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(aes67_resampler PUBLIC cxx_std_20)
target_compile_options(aes67_resampler PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
# The dot products of the resampler, and nothing in them that -O3 may not do.
set_source_files_properties(Resampler.cpp FilterTable.cpp PROPERTIES
    COMPILE_OPTIONS "$<$<CONFIG:Release,RelWithDebInfo>:-O3>")
