cmake_minimum_required(VERSION 3.16)

# macOS: if the default SDK is newer than the linker, use one that links.
# Must run before project(). See README, Troubleshooting.
if(APPLE AND NOT DEFINED CMAKE_OSX_SYSROOT AND NOT DEFINED ENV{SDKROOT})
  execute_process(COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/find_sdk.sh
                  OUTPUT_VARIABLE FLAXC_SDK OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(FLAXC_SDK)
    message(STATUS "flaxc: using SDK ${FLAXC_SDK} (default SDK does not link)")
    set(CMAKE_OSX_SYSROOT ${FLAXC_SDK} CACHE PATH "SDK that the linker accepts")
  endif()
endif()

project(flaxc CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)

set(FLAXC_SOURCES
  src/diag.cpp
  src/lexer.cpp
  src/parser.cpp
  src/consteval.cpp
  src/sema.cpp
  src/core_ir.cpp
  src/lower.cpp
  src/opt.cpp
  src/aig.cpp
  src/railmap.cpp
  src/netlist.cpp
  src/build_netlist.cpp
  src/verilog.cpp
  src/al_cells_v.cpp
  src/cellmap.cpp
  src/interp.cpp
  src/tbgen.cpp
  src/dot.cpp
)

add_library(flaxcore STATIC ${FLAXC_SOURCES})
target_include_directories(flaxcore PUBLIC src)

add_executable(flaxc src/main.cpp)
target_link_libraries(flaxc flaxcore)

enable_testing()
add_subdirectory(tests)
