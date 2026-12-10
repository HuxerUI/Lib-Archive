cmake_minimum_required(VERSION 3.20)
project(huxerui_archive_dependencies LANGUAGES C)

include(ArchiveOptions.cmake)
set(HUXERUI_ARCHIVE_DEPENDENCIES_ONLY ON)
include(ArchiveDependencies.cmake)
huxerui_archive_add_dependencies()

# mcpp builds these with its resolved target toolchain through mcpp.deps.cmake.
function(install_archive_dependency target name)
    set_target_properties(${target} PROPERTIES
            OUTPUT_NAME "huxerui_archive_dep_${name}"
            ARCHIVE_OUTPUT_NAME "huxerui_archive_dep_${name}"
            PREFIX "${CMAKE_STATIC_LIBRARY_PREFIX}"
            DEBUG_POSTFIX "")
    foreach(configuration IN ITEMS RELEASE DEBUG MINSIZEREL RELWITHDEBINFO)
        set_target_properties(${target} PROPERTIES
                ARCHIVE_OUTPUT_NAME_${configuration} "huxerui_archive_dep_${name}"
                OUTPUT_NAME_${configuration} "huxerui_archive_dep_${name}")
    endforeach ()
    install(TARGETS ${target} ARCHIVE DESTINATION lib)
endfunction()

install_archive_dependency(archive_static archive)
FetchContent_GetProperties(huxerui_archive_libarchive)
install(FILES "${huxerui_archive_libarchive_SOURCE_DIR}/libarchive/archive.h"
        "${huxerui_archive_libarchive_SOURCE_DIR}/libarchive/archive_entry.h" DESTINATION include)

if (TARGET zlibstatic)
    install_archive_dependency(zlibstatic zlib)
    FetchContent_GetProperties(huxerui_archive_zlib)
    install(FILES "${huxerui_archive_zlib_SOURCE_DIR}/zlib.h"
            "${huxerui_archive_zlib_BINARY_DIR}/zconf.h" DESTINATION include)
endif ()
if (TARGET libzstd_static)
    install_archive_dependency(libzstd_static zstd)
    FetchContent_GetProperties(huxerui_archive_zstd)
    install(FILES "${huxerui_archive_zstd_SOURCE_DIR}/lib/zstd.h"
            "${huxerui_archive_zstd_SOURCE_DIR}/lib/zstd_errors.h" DESTINATION include)
endif ()
if (TARGET liblzma)
    install_archive_dependency(liblzma lzma)
    FetchContent_GetProperties(huxerui_archive_lzma)
    install(DIRECTORY "${huxerui_archive_lzma_SOURCE_DIR}/src/liblzma/api/" DESTINATION include
            FILES_MATCHING PATTERN "*.h")
endif ()
if (TARGET huxerui_archive_bzip2_static)
    install_archive_dependency(huxerui_archive_bzip2_static bzip2)
    FetchContent_GetProperties(huxerui_archive_bzip2)
    install(FILES "${huxerui_archive_bzip2_SOURCE_DIR}/bzlib.h" DESTINATION include)
endif ()
