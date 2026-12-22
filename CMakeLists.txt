# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.20)
project(ReedBrowser VERSION 0.7.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(SQLite3 REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(WEBKIT REQUIRED IMPORTED_TARGET webkitgtk-6.0)
pkg_check_modules(WEBKITWP REQUIRED IMPORTED_TARGET webkitgtk-web-process-extension-6.0)
pkg_check_modules(JSONGLIB REQUIRED IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)

# Embed the in-page browser.* implementation as a C++ raw string.
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/src/ext/api.js REED_API_JS)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gen/ext/api_js.h
  "// Generated from src/ext/api.js - do not edit.\n#pragma once\nstatic const char kReedApiJs[] = R\"REEDJS(${REED_API_JS})REEDJS\";\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ext/api.js)

add_executable(reedbrowser src/main.cpp src/extensions.cpp src/filters.cpp)
set_property(SOURCE src/extensions.cpp APPEND PROPERTY OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ext_apis.inc)
target_include_directories(reedbrowser PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/gen)
target_link_libraries(reedbrowser PRIVATE PkgConfig::GTK4 PkgConfig::WEBKIT PkgConfig::JSONGLIB PkgConfig::LIBARCHIVE PkgConfig::CURL SQLite::SQLite3)
target_compile_options(reedbrowser PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
target_compile_definitions(reedbrowser PRIVATE REEDBROWSER_VERSION="${PROJECT_VERSION}" REEDBROWSER_EXT_VERSION="${PROJECT_VERSION}"
  REEDBROWSER_WEBPROCESS_DIR="${CMAKE_INSTALL_FULL_LIBDIR}/reedbrowser/web-process-extensions")

# Loaded by WebKit into each web process: blocking webRequest for extensions (see src/webprocess/).
# Built next to the executable so ./build/reedbrowser finds it without installing.
add_library(reed-webprocess MODULE src/webprocess/reed-webprocess.cpp)
set_target_properties(reed-webprocess PROPERTIES PREFIX "lib" LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/web-process-extensions)
target_include_directories(reed-webprocess PRIVATE src)
target_link_libraries(reed-webprocess PRIVATE PkgConfig::WEBKITWP PkgConfig::JSONGLIB)
target_compile_options(reed-webprocess PRIVATE -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden)
add_dependencies(reedbrowser reed-webprocess)

# Unit tests (ctest). Both are standalone programs; the DNR one also asks WebKit to compile the rules.
include(CTest)
if(BUILD_TESTING)
  add_executable(test-dnr tools/test-dnr.cpp)
  target_include_directories(test-dnr PRIVATE src)
  target_link_libraries(test-dnr PRIVATE PkgConfig::WEBKIT PkgConfig::JSONGLIB)
  add_executable(test-abp tools/test-abp.cpp)
  target_include_directories(test-abp PRIVATE src)
  target_link_libraries(test-abp PRIVATE PkgConfig::WEBKIT PkgConfig::JSONGLIB)
  add_test(NAME release-validation COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/validate-release.py WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME dnr-conversion COMMAND test-dnr)
  add_test(NAME abp-parser COMMAND test-abp)
  add_executable(test-urlutil tools/test-urlutil.cpp)
  target_include_directories(test-urlutil PRIVATE src)
  target_link_libraries(test-urlutil PRIVATE PkgConfig::WEBKIT)
  add_test(NAME url-and-match-patterns COMMAND test-urlutil)
  add_executable(test-store tools/test-store.cpp)
  target_include_directories(test-store PRIVATE src)
  target_link_libraries(test-store PRIVATE PkgConfig::GTK4 SQLite::SQLite3)
  add_test(NAME store COMMAND test-store)
  add_test(NAME extension-install COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/test-install.py $<TARGET_FILE:reedbrowser>)
  # Drives the real browser on a private X server. Off by default: it takes 30 seconds and depends on timing.
  option(REED_UI_TESTS "Also run tools/test-browser.py (needs Xvfb, dbus-daemon and libXtst)" OFF)
  if(REED_UI_TESTS)
    add_test(NAME browser COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/test-browser.py $<TARGET_FILE:reedbrowser>)
    set_tests_properties(browser PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  endif()
  add_test(NAME extension-api-js-syntax COMMAND sh -c "command -v node >/dev/null || exit 77; { echo '(function(__cfg){'; cat '${CMAKE_CURRENT_SOURCE_DIR}/src/ext/api.js'; echo '})({})'; } > '${CMAKE_CURRENT_BINARY_DIR}/api-check.js' && node --check '${CMAKE_CURRENT_BINARY_DIR}/api-check.js'")
  set_tests_properties(extension-api-js-syntax PROPERTIES SKIP_RETURN_CODE 77)  # no node: skipped, not passed
  add_executable(test-importer tools/test-importer.cpp)  # makes its own sample files; or pass a folder with real ones
  target_include_directories(test-importer PRIVATE src)
  target_link_libraries(test-importer PRIVATE PkgConfig::JSONGLIB SQLite::SQLite3)
  add_test(NAME bookmark-import COMMAND test-importer)
endif()

install(TARGETS reedbrowser RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS reed-webprocess LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/reedbrowser/web-process-extensions)
install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/reedbrowser)
install(FILES packaging/reedbrowser.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
