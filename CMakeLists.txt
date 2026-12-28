cmake_minimum_required(VERSION 3.21)
project(QuirewiseDeflate VERSION 0.9.0 LANGUAGES C)

# Quirewise DEFLATE: standalone RFC 1951/1950/1952 codec with no dependencies.
# Standalone package so PNG (and anything else that needs DEFLATE)
# can consume it as an ordinary package.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CTest)

option(QUIREWISE_DEFLATE_BUILD_SHARED "Build as a shared library" OFF)
option(QUIREWISE_DEFLATE_BUILD_TOOL "Build the deflate command line tool" ON)

if(QUIREWISE_DEFLATE_BUILD_SHARED)
    set(QW_LIBRARY_TYPE SHARED)
else()
    set(QW_LIBRARY_TYPE STATIC)
endif()

if(NOT TARGET Quirewise::Types)
    if(QUIREWISE_TYPES_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_TYPES_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-types")
    else()
        find_package(QuirewiseTypes CONFIG REQUIRED)
    endif()
endif()

add_library(quirewise_deflate ${QW_LIBRARY_TYPE}
    src/inflate.c
    src/inflate_stream.c
    src/deflate_encode.c
    src/zlib_stored.c
    src/checksum.c)
add_library(Quirewise::Deflate ALIAS quirewise_deflate)
set_target_properties(quirewise_deflate PROPERTIES
    EXPORT_NAME Deflate
    OUTPUT_NAME quirewise_deflate
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
target_link_libraries(quirewise_deflate PUBLIC Quirewise::Types)
target_compile_features(quirewise_deflate PUBLIC c_std_11)
target_include_directories(quirewise_deflate
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(quirewise_deflate PRIVATE /W4)
else()
    target_compile_options(quirewise_deflate PRIVATE -Wall -Wextra -Wpedantic
        -Wshadow -Wstrict-prototypes -Wmissing-prototypes)
endif()

if(QUIREWISE_DEFLATE_BUILD_TOOL)
    add_executable(deflatecmd tools/deflatetool.c)
    target_compile_features(deflatecmd PRIVATE c_std_11)
    target_link_libraries(deflatecmd PRIVATE Quirewise::Deflate)
    if(MSVC)
        target_compile_options(deflatecmd PRIVATE /W4)
    else()
        target_compile_options(deflatecmd PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    install(TARGETS deflatecmd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

install(TARGETS quirewise_deflate EXPORT QuirewiseDeflateTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT QuirewiseDeflateTargets
    NAMESPACE Quirewise::
    FILE QuirewiseDeflateTargets.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseDeflate)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/QuirewiseDeflateConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseDeflateConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseDeflate)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseDeflateConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseDeflateConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseDeflateConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseDeflate)

if(BUILD_TESTING)
    function(qw_deflate_test name source)
        add_executable(${name} ${source})
        target_compile_features(${name} PRIVATE c_std_11)
        target_link_libraries(${name} PRIVATE Quirewise::Deflate)
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "QW_DEFLATE_DATA_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/deflate")
    endfunction()

    qw_deflate_test(quirewise_deflate_test tests/deflate_test.c)
    qw_deflate_test(quirewise_deflate_fuzz_smoke tests/deflate_fuzz_smoke.c)
    qw_deflate_test(quirewise_deflate_inflate_stream_test
        tests/inflate_stream_test.c)
    qw_deflate_test(quirewise_deflate_inflate_resume_test
        tests/inflate_resume_test.c)

    if(TARGET deflatecmd)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME quirewise_deflate_tool
                COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/deflate_tool_test.py"
                        "$<TARGET_FILE:deflatecmd>"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/deflate")
        else()
            message(STATUS "Python3 not found; quirewise_deflate_tool is skipped")
        endif()
    endif()
endif()
