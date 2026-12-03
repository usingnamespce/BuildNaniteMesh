# METIS 5.1.0 (Debian repack of upstream METIS + GKlib; archive hash pinned).
# Build only the library, without invoking the obsolete upstream CMake project.
include(FetchContent)
FetchContent_Declare(metis_source
    URL https://deb.debian.org/debian/pool/main/m/metis/metis_5.1.0.dfsg.orig.tar.xz
    URL_HASH SHA256=c50a88b92b01fa3972c5c92cf50117f126c62589b8f793657c7d865c59c23615
    TLS_VERIFY TRUE
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(metis_source)
if(NOT EXISTS "${metis_source_SOURCE_DIR}/include/metis.h" OR
   NOT EXISTS "${metis_source_SOURCE_DIR}/GKlib/GKlib.h")
    message(FATAL_ERROR "METIS 5.1.0 source or bundled GKlib not found; check FETCHCONTENT_SOURCE_DIR_METIS_SOURCE")
endif()
file(GLOB metis_sources "${metis_source_SOURCE_DIR}/libmetis/*.c" "${metis_source_SOURCE_DIR}/GKlib/*.c")
add_library(nanite_metis STATIC ${metis_sources})
target_include_directories(nanite_metis SYSTEM PUBLIC "${metis_source_SOURCE_DIR}/include"
    PRIVATE "${metis_source_SOURCE_DIR}/GKlib" "${metis_source_SOURCE_DIR}/libmetis")
if(MSVC)
    # Parse the modern CRT declarations before GKlib defines its legacy rint macro.
    target_compile_options(nanite_metis PRIVATE /FImath.h)
    target_compile_definitions(nanite_metis PRIVATE WIN32 MSC _CRT_SECURE_NO_DEPRECATE USE_GKREGEX "__thread=__declspec(thread)")
elseif(UNIX)
    target_link_libraries(nanite_metis PUBLIC m)
endif()
