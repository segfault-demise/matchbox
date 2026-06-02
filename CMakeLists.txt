cmake_minimum_required(VERSION 3.16)
project(MatchBox CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)

include_directories(${CMAKE_SOURCE_DIR}/include)

add_library(matchbox STATIC
  src/types.cpp
  src/order_book.cpp
  src/exchange.cpp
  src/simulator.cpp)

add_executable(demo apps/demo.cpp)
target_link_libraries(demo matchbox)

add_executable(sim apps/sim.cpp)
target_link_libraries(sim matchbox)

add_executable(replay apps/replay.cpp)
target_link_libraries(replay matchbox)

add_executable(mb_test tests/test_main.cpp)
target_link_libraries(mb_test matchbox)

enable_testing()
add_test(NAME unit COMMAND mb_test)
