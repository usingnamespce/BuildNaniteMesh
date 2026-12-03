cmake_minimum_required(VERSION 3.24)
project(BuildNaniteMesh VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
option(NANITE_ENABLE_METIS "Download and build the pinned METIS dependency" ON)

add_library(nanite_mesh STATIC src/build.cpp src/format.cpp src/layout.cpp src/partition.cpp src/dag.cpp src/simplify.cpp)
target_include_directories(nanite_mesh PUBLIC include)
target_compile_features(nanite_mesh PUBLIC cxx_std_20)
if(NANITE_ENABLE_METIS)
    enable_language(C)
    include(cmake/Metis.cmake)
    target_link_libraries(nanite_mesh PRIVATE nanite_metis)
    target_compile_definitions(nanite_mesh PRIVATE NANITE_HAS_METIS=1)
endif()

add_executable(nanite_build app/main.cpp app/obj.cpp)
target_link_libraries(nanite_build PRIVATE nanite_mesh)
