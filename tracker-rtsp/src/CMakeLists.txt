cmake_minimum_required(VERSION 3.22)
project(sei_metadata_injector_extractor LANGUAGES C)

set(_deepstream_default "/opt/nvidia/deepstream/deepstream")
if(DEFINED ENV{DEEPSTREAM_DIR} AND NOT "$ENV{DEEPSTREAM_DIR}" STREQUAL "")
    set(_deepstream_default "$ENV{DEEPSTREAM_DIR}")
endif()
set(DEEPSTREAM_DIR "${_deepstream_default}" CACHE PATH "DeepStream SDK directory")

find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTREAMER REQUIRED IMPORTED_TARGET gstreamer-video-1.0>=1.22)
option(TRACKER_SOFTWARE_ONLY "Build a receiver without DeepStream or NVIDIA libraries" OFF)

if(TRACKER_SOFTWARE_ONLY)
    set(app sei-metadata-receiver-software)
else()
    set(app sei-metadata-injector-extractor)
endif()
add_executable(${app} sei-metadata-injector-extractor.c)
set_target_properties(${app} PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
    OUTPUT_NAME "${app}-${CMAKE_SYSTEM_PROCESSOR}")
target_link_libraries(${app} PRIVATE PkgConfig::GSTREAMER)

if(TRACKER_SOFTWARE_ONLY)
    pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
    target_compile_definitions(${app} PRIVATE TRACKER_SOFTWARE)
    target_link_libraries(${app} PRIVATE PkgConfig::CAIRO)
else()
    find_path(DEEPSTREAM_INCLUDE_DIR gstnvdsmeta.h
        PATHS "${DEEPSTREAM_DIR}/includes" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_library(DEEPSTREAM_GST_META nvdsgst_meta
        PATHS "${DEEPSTREAM_DIR}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_library(DEEPSTREAM_META nvds_meta
        PATHS "${DEEPSTREAM_DIR}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    target_include_directories(${app} PRIVATE "${DEEPSTREAM_INCLUDE_DIR}")
    target_link_libraries(${app} PRIVATE "${DEEPSTREAM_GST_META}" "${DEEPSTREAM_META}")
endif()
