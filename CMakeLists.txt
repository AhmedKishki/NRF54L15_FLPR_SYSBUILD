#
# Copyright (c) 2018 Nordic Semiconductor
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(peripheral_uart)

# ---------------------------------------------------------------------------
# Embed the FLPR firmware.
#
# The FLPR is built as a separate sysbuild image (see sysbuild.cmake). Its
# zephyr.bin is turned into a C array in flpr_firmware.h and compiled into this
# app, so the app plus FLPR are one image. The header is regenerated whenever
# the FLPR binary changes. sysbuild builds the flpr image before this one, so
# the .bin is present when the command below runs.
# ---------------------------------------------------------------------------
set(FLPR_BIN "${CMAKE_BINARY_DIR}/../flpr/zephyr/zephyr.bin")
set(FLPR_HDR "${CMAKE_CURRENT_BINARY_DIR}/include/flpr_firmware.h")
set(BIN2HDR  "${CMAKE_CURRENT_SOURCE_DIR}/scripts/bin_to_header.py")

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/include")

add_custom_command(
    OUTPUT  "${FLPR_HDR}"
    COMMAND "${PYTHON_EXECUTABLE}" -X utf8
                "${BIN2HDR}"
                --input      "${FLPR_BIN}"
                --output     "${FLPR_HDR}"
                --array-name flpr_firmware
    DEPENDS "${FLPR_BIN}" "${BIN2HDR}"
    COMMENT "Generating FLPR firmware header from zephyr.bin"
    VERBATIM
)

add_custom_target(flpr_header_gen DEPENDS "${FLPR_HDR}")
add_dependencies(app flpr_header_gen)
target_include_directories(app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/include")

# NORDIC SDK APP START
target_sources(app PRIVATE
    src/main.c
    src/lin/lin.c
    src/ble/ble.c
    src/btn/btn.c
    src/rgb/rgb.c
    src/comm/comm.c
    src/ipc/ipc.c
    src/flpr/flpr.c
)

target_include_directories(app PRIVATE
  src
  src/comm
  src/lin
  src/ble
  src/btn
  src/rgb
  src/ipc
  src/flpr
)