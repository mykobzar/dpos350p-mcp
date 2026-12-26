cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.16.0")   # T8 (2026-12-25): no compiled-in passwords — start-up states, first-setup page, passwords in NVS (the T8 specification). 0.15.0 — M1-S (merge of M1-A — key per S3 §5.3, §5.4; M1-B — network S1–S8, S3 §2; install flag per S3 2.16 §6.2; 2026-11-27). 0.14.3 — M0.2
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dposesp)
# mdns (third-party component) gives a strncpy warning when optimised for speed, and IDF treats it as an error.
idf_component_get_property(mdns_lib espressif__mdns COMPONENT_LIB)
target_compile_options(${mdns_lib} PRIVATE -Wno-error=stringop-truncation)
