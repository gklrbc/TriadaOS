cmake_minimum_required(VERSION 3.16)

# TriadaOS — custom firmware for Triada (LilyGO T-Display S3 + CC1101 + nRF24 + SD + IR).
# Components live in ./components; the entry point is ./main.

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(triadaos)
