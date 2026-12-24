cmake_minimum_required(VERSION 3.10)
project(LA7ZA CXX)
add_library(LA7ZA SHARED LA7ZA.cpp)
target_link_libraries(LA7ZA log android dl)