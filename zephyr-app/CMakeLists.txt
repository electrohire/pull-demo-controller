# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(uno_r4_dual_ble_peripheral)

target_sources(app PRIVATE src/main.c src/lift.cpp)

# Diagnostic register stream (docs/reg-stream.md): compiled only
# when CONFIG_LIFT_REG_STREAM is enabled; the product build is
# untouched by it.
target_sources_ifdef(CONFIG_LIFT_REG_STREAM app PRIVATE src/reg_stream.c)
