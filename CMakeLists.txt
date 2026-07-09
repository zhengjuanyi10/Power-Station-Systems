# 项目顶层 CMake：只负责接入 ESP-IDF 构建系统和全局构建策略。
cmake_minimum_required(VERSION 3.16)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 精简构建，只拉入 main 及其直接依赖，减少无关组件带来的变量。
idf_build_set_property(MINIMAL_BUILD ON)
project(power_station)
