cmake_minimum_required(VERSION 3.25)

project(Zeno LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(compiler/stage0)
add_subdirectory(runtime/stage0)
