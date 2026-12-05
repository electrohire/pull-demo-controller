# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(pull_down_controller)

target_sources(app PRIVATE src/main.c src/pull_down.cpp)

# Diagnostic register stream (docs/reg-stream.md): compiled only
# when CONFIG_PULL_DOWN_REG_STREAM is enabled; the product build is
# untouched by it.
target_sources_ifdef(CONFIG_PULL_DOWN_REG_STREAM app PRIVATE src/reg_stream.c)
