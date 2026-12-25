# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.25)
project(odin-param VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CTest)

option(ODIN_PARAM_SERVICE "Build odin-paramd, the ubus service" OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)

add_library(odin-param SHARED src/param.cpp)
target_include_directories(odin-param PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(odin-param PRIVATE PkgConfig::JSONC)
target_compile_options(odin-param PRIVATE -Wall -Wextra -Os)
set_target_properties(odin-param PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 0)

install(TARGETS odin-param LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/odin/param.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/odin)
# The ucode client of the service: import * as param from 'odin.param'
install(FILES ucode/odin/param.uc DESTINATION ${CMAKE_INSTALL_DATADIR}/ucode/odin)
# The command-line client, a ucode script: param list, get, set, reset
install(PROGRAMS ucode/param DESTINATION ${CMAKE_INSTALL_BINDIR})

if(ODIN_PARAM_SERVICE)
    add_subdirectory(service)
endif()

if(BUILD_TESTING)
    add_executable(test_param tests/test_param.cpp)
    target_link_libraries(test_param PRIVATE odin-param)
    target_compile_options(test_param PRIVATE -Wall -Wextra)
    add_test(NAME param COMMAND test_param ${CMAKE_CURRENT_SOURCE_DIR}/tests/data)

    # A session with the running service; needs ubusd and ubus.
    find_program(UBUSD_EXECUTABLE ubusd)
    find_program(UBUS_EXECUTABLE ubus)
    if(ODIN_PARAM_SERVICE AND UBUSD_EXECUTABLE AND UBUS_EXECUTABLE)
        add_test(NAME service
                 COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.sh $<TARGET_FILE:odin-paramd>)
    endif()

    # The Python tests run in the project's uv environment.
    find_program(UV_EXECUTABLE uv)
    if(UV_EXECUTABLE)
        add_test(NAME python
                 COMMAND ${UV_EXECUTABLE} run --project ${CMAKE_CURRENT_SOURCE_DIR}
                         python -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p "test_*.py")
        set_tests_properties(python PROPERTIES ENVIRONMENT "TEST_CXX=${CMAKE_CXX_COMPILER}")
    endif()
endif()
