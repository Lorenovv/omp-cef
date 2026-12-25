cmake_minimum_required(VERSION 3.21)
project(BundlePacker LANGUAGES CXX)

find_package(miniz CONFIG REQUIRED)

add_executable(${PROJECT_NAME} main.cpp)

add_win_version_resource(
    ${PROJECT_NAME}
        VERSION "1.0.0.0"
        COMPANY "Malinovka"
        PRODUCT_NAME "OMP CEF MPAK Packer"
        FILE_DESC "Encrypted bundle.pak builder for omp-cef"
        INTERNAL_NAME "bundle_packer"
        COPYRIGHT "Copyright (c) 2026"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    Shared
    miniz::miniz
)

set_target_properties(${PROJECT_NAME} PROPERTIES
    OUTPUT_NAME "bundle_packer"
)
