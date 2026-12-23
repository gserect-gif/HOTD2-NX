cmake_minimum_required(VERSION 3.24)
project(hotd2_nx VERSION 1.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DREAM_RENDERER OFF CACHE BOOL "" FORCE)
set(DREAM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DREAM_WERROR OFF CACHE BOOL "" FORCE)

option(DREAM_DEV_INTERPRETER "Enable SH-4 interpreter fallback" ON)

set(HOTD2_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/private" CACHE PATH "Private game workspace")

add_subdirectory(dream-recomp engine)
add_subdirectory(hotd2-fresh fresh)
