# SPDX-License-Identifier: Apache-2.0
find_library(UBOX_LIBRARY ubox REQUIRED)
find_library(UBUS_LIBRARY ubus REQUIRED)
find_path(UBUS_INCLUDE_DIR libubus.h REQUIRED)

add_executable(odin-paramd main.cpp)
target_include_directories(odin-paramd PRIVATE ${UBUS_INCLUDE_DIR})
target_link_libraries(odin-paramd PRIVATE odin-param ${UBUS_LIBRARY} ${UBOX_LIBRARY})
target_compile_options(odin-paramd PRIVATE -Wall -Wextra -Os)

install(TARGETS odin-paramd RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
