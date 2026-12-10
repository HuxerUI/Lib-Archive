include(FetchContent)

if (POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif ()

FetchContent_Declare(huxerui_archive_zlib
    URL https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v1.4
    URL_HASH SHA256=4331355048E286908260FDBEAA0B8CF75CEAF2907C75855A093A6487C7032AAA
)
FetchContent_Declare(huxerui_archive_zstd
    URL https://codeload.github.com/facebook/zstd/tar.gz/refs/tags/v1.5.7
    URL_HASH SHA256=37D7284556B20954E56E1CA85B80226768902E2EDABD3B649E9E72C0C9012EE3
    SOURCE_SUBDIR build/cmake
)
FetchContent_Declare(huxerui_archive_libarchive
    URL https://codeload.github.com/libarchive/libarchive/tar.gz/refs/tags/v3.8.11
    URL_HASH SHA256=6E9560B2E0659FF688C5EFB7717A68BB06B28EF65A69ADDCD6C424EAF9C319B1
)
FetchContent_Declare(huxerui_archive_lzma
    URL https://codeload.github.com/tukaani-project/xz/tar.gz/refs/tags/v5.8.5
    URL_HASH SHA256=BB8CD43164DF8CC54ED3359A66A78E8805A1FED0D40C7BAC04BA89FAC837C4F1
)
FetchContent_Declare(huxerui_archive_bzip2
    URL https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
    URL_HASH SHA256=AB5A03176EE106D3F0FA90E381DA478DDAE405918153CCA248E682CD0C4A2269
    SOURCE_SUBDIR huxerui-no-cmake
)

function(huxerui_archive_add_dependencies)
    if (POLICY CMP0126)
        set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    endif ()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(dependencies archive_static)

    # Derive codec dependencies from their consumers, including methods inside 7z.
    set(ENABLE_ZLIB OFF)
    set(HAVE_LIBZ OFF)
    set(HAVE_ZLIB_H OFF)
    if (HUXERUI_ARCHIVE_ENABLE_ZIP OR HUXERUI_ARCHIVE_ENABLE_GZIP
            OR HUXERUI_ARCHIVE_ENABLE_7Z OR HUXERUI_ARCHIVE_ENABLE_CAB)
        set(ZLIB_BUILD_SHARED OFF)
        set(ZLIB_BUILD_STATIC ON)
        set(ZLIB_BUILD_TESTING OFF)
        set(ZLIB_INSTALL OFF)
        FetchContent_MakeAvailable(huxerui_archive_zlib)
        set(ZLIB_INCLUDE_DIR "${huxerui_archive_zlib_SOURCE_DIR}")
        set(ZLIB_LIBRARY zlibstatic)
        set(ZLIB_LIBRARIES zlibstatic)
        set(ENABLE_ZLIB ON)
        list(APPEND dependencies zlibstatic)
    endif ()

    set(ENABLE_ZSTD OFF)
    set(HAVE_LIBZSTD OFF)
    set(HAVE_ZSTD_H OFF)
    if (HUXERUI_ARCHIVE_ENABLE_ZSTD)
        set(ZSTD_BUILD_SHARED OFF)
        set(ZSTD_BUILD_STATIC ON)
        set(ZSTD_BUILD_PROGRAMS OFF)
        set(ZSTD_BUILD_TESTS OFF)
        set(ZSTD_MULTITHREAD_SUPPORT OFF)
        set(ZSTD_LEGACY_SUPPORT OFF)
        set(ZSTD_BUILD_DICTBUILDER OFF)
        FetchContent_MakeAvailable(huxerui_archive_zstd)
        set(ZSTD_INCLUDE_DIR "${huxerui_archive_zstd_SOURCE_DIR}/lib")
        set(ZSTD_LIBRARY libzstd_static)
        set(HAVE_LIBZSTD ON)
        set(HAVE_ZSTD_H ON)
        set(HAVE_ZSTD_compressStream ON)
        set(HAVE_ZSTD_minCLevel ON)
        set(ENABLE_ZSTD ON)
        list(APPEND dependencies libzstd_static)
    endif ()

    set(ENABLE_LZMA OFF)
    set(HAVE_LIBLZMA OFF)
    set(HAVE_LZMA_H OFF)
    if (HUXERUI_ARCHIVE_ENABLE_7Z OR HUXERUI_ARCHIVE_ENABLE_XZ)
        set(XZ_THREADS no)
        set(XZ_NLS OFF)
        set(XZ_DOC OFF)
        set(XZ_TOOL_XZ OFF)
        set(XZ_TOOL_XZDEC OFF)
        set(XZ_TOOL_LZMADEC OFF)
        set(XZ_TOOL_LZMAINFO OFF)
        set(XZ_EXTERNAL_SHA256 OFF)
        FetchContent_MakeAvailable(huxerui_archive_lzma)
        target_include_directories(liblzma INTERFACE
                "$<BUILD_INTERFACE:${huxerui_archive_lzma_SOURCE_DIR}/src/liblzma/api>")
        set(LIBLZMA_INCLUDE_DIR "${huxerui_archive_lzma_SOURCE_DIR}/src/liblzma/api")
        set(LIBLZMA_LIBRARY liblzma)
        set(LIBLZMA_HAS_AUTO_DECODER ON)
        set(LIBLZMA_HAS_EASY_ENCODER ON)
        set(LIBLZMA_HAS_LZMA_PRESET ON)
        set(WITHOUT_LZMA_API_STATIC OFF)
        set(LZMA_API_STATIC ON)
        set(HAVE_LZMA_STREAM_ENCODER_MT OFF)
        set(ENABLE_LZMA ON)
        list(APPEND dependencies liblzma)
    endif ()

    set(ENABLE_BZip2 OFF)
    set(HAVE_LIBBZ2 OFF)
    set(HAVE_BZLIB_H OFF)
    if (HUXERUI_ARCHIVE_ENABLE_BZIP2)
        FetchContent_MakeAvailable(huxerui_archive_bzip2)
        set(bzip2_sources)
        foreach(source IN ITEMS blocksort huffman crctable randtable compress decompress bzlib)
            list(APPEND bzip2_sources "${huxerui_archive_bzip2_SOURCE_DIR}/${source}.c")
        endforeach ()
        add_library(huxerui_archive_bzip2_static STATIC ${bzip2_sources})
        target_include_directories(huxerui_archive_bzip2_static PUBLIC "${huxerui_archive_bzip2_SOURCE_DIR}")
        set(BZIP2_INCLUDE_DIR "${huxerui_archive_bzip2_SOURCE_DIR}")
        set(BZIP2_LIBRARY_RELEASE huxerui_archive_bzip2_static)
        set(BZIP2_NEED_PREFIX ON)
        set(USE_BZIP2_DLL OFF)
        set(USE_BZIP2_STATIC ON)
        set(ENABLE_BZip2 ON)
        list(APPEND dependencies huxerui_archive_bzip2_static)
    endif ()

    set(ENABLE_WERROR OFF)
    set(POSIX_REGEX_LIB NONE)
    foreach(feature IN ITEMS OPENSSL MBEDTLS NETTLE MD LIBB2 LZ4 LZO LIBXML2 BSDXML EXPAT
            WIN32_XMLLITE PCREPOSIX PCRE2POSIX LIBGCC CNG TAR CPIO CAT UNZIP XATTR ACL
            ICONV TEST INSTALL)
        set(ENABLE_${feature} OFF)
    endforeach ()
    FetchContent_MakeAvailable(huxerui_archive_libarchive)
    set(archive_dependency_targets ${dependencies} PARENT_SCOPE)
endfunction()

if (HUXERUI_ARCHIVE_DEPENDENCIES_ONLY)
    return()
endif ()

huxerui_archive_add_dependencies()
target_link_libraries(huxerui_archive PRIVATE ${archive_dependency_targets})
if (IOS)
    # The SDK assembles the iOS core from its registered static library inputs.
    set_property(TARGET huxerui_archive APPEND PROPERTY HUXERUI_LIBRARIES ${archive_dependency_targets})
    set_property(TARGET huxerui_archive APPEND PROPERTY HUXERUI_REQUESTED_LIBRARY_TARGETS ${archive_dependency_targets})
endif ()
target_compile_definitions(huxerui_archive PRIVATE LIBARCHIVE_STATIC)
if (WIN32)
    target_compile_definitions(huxerui_archive PRIVATE NOMINMAX)
endif ()
