cmake_minimum_required(VERSION 3.16)

# ESP-IDF project build. Requires the ESP-IDF build environment to be sourced:
#   . $IDF_PATH/export.sh
# Then:
#   idf.py set-target esp32s3
#   idf.py menuconfig        (optional, pins/clocks exposed via Kconfig.projbuild)
#   idf.py build
#   idf.py -p /dev/ttyUSB0 flash monitor
#
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3_ili9341_xpt2046_touch_test)
