cmake_minimum_required(VERSION 3.20)
project(archive_web_tests LANGUAGES C CXX)
if (NOT EMSCRIPTEN)
    message(FATAL_ERROR "Archive Web tests require the Emscripten toolchain")
endif ()

set(BUILD_TESTING OFF)
list(APPEND CMAKE_PREFIX_PATH "${HUXERUI_HOME}" "$ENV{HUXERUI_HOME}")
find_package(HuxerUI CONFIG REQUIRED COMPONENTS static testing)
add_subdirectory(../.. archive-library)

# These windowless tests also run in Node; keep the SDK's filesystem integration.
foreach(core IN ITEMS HuxerUI::huxerui HuxerUI::huxerui_static)
    get_target_property(options ${core} INTERFACE_LINK_OPTIONS)
    list(FILTER options EXCLUDE REGEX "^-s(EXPORTED_RUNTIME_METHODS|ENVIRONMENT|EXPORT_NAME)=")
    set_property(TARGET ${core} PROPERTY INTERFACE_LINK_OPTIONS "${options}")
endforeach ()

foreach(test IN ITEMS format async)
    add_executable(archive_web_${test} ../${test}_test.cpp)
    target_compile_features(archive_web_${test} PRIVATE cxx_std_20)
    target_link_libraries(archive_web_${test} PRIVATE HuxerUI::Archive HuxerUI::testing)
    set_target_properties(archive_web_${test} PROPERTIES SUFFIX .mjs)
    target_link_options(archive_web_${test} PRIVATE
            -sENVIRONMENT=web,node
            -sEXPORT_NAME=createArchiveTest
            -sEXPORTED_RUNTIME_METHODS=FS,callMain,stringToNewUTF8
            -sEXPORTED_FUNCTIONS=_main
            -sINVOKE_RUN=0)
endforeach ()
target_compile_definitions(archive_web_format PRIVATE ARCHIVE_TEST_FIXTURES="/fixtures")
foreach(feature IN ITEMS ZIP TAR GZIP ZSTD 7Z RAR XZ BZIP2 CAB)
    target_compile_definitions(archive_web_format PRIVATE
            HUXERUI_ARCHIVE_ENABLE_${feature}=$<BOOL:${HUXERUI_ARCHIVE_ENABLE_${feature}}>)
endforeach ()
target_link_options(archive_web_format PRIVATE
        "SHELL:--embed-file \"${CMAKE_CURRENT_SOURCE_DIR}/../fixtures@/fixtures\"")
file(GLOB fixture_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../fixtures/*")
set_property(TARGET archive_web_format APPEND PROPERTY LINK_DEPENDS ${fixture_files})
