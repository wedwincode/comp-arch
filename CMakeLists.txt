cmake_minimum_required(VERSION 3.28)
project(comp_arch)

set(CMAKE_CXX_STANDARD 23)

add_executable(comp_arch lab1/bmp_tool.cpp)

if (MINGW)
    target_link_options(comp_arch PRIVATE -static-libgcc -static-libstdc++ -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic)
endif()
