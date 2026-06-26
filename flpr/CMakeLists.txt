#
# Copyright (c) 2018 Nordic Semiconductor
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(flpr)

# NORDIC SDK APP START
target_sources(app PRIVATE 
    src/main.c
    src/comm/comm.c
    src/ipc/ipc.c
)

target_include_directories(app PRIVATE
  src
  src/comm
  src/ipc
)