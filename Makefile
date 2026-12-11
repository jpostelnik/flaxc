# Plain-make fallback for machines without CMake. `make` builds build/flaxc.
CXX ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
SRCS := $(filter-out src/main.cpp, $(wildcard src/*.cpp))
OBJS := $(patsubst src/%.cpp, build/obj/%.o, $(SRCS))

# macOS: use an SDK the linker can read (see README, Troubleshooting).
ifeq ($(shell uname),Darwin)
SDK_FOUND := $(shell sh scripts/find_sdk.sh)
ifneq ($(SDK_FOUND),)
export SDKROOT := $(SDK_FOUND)
endif
endif

all: build/flaxc

build/obj/%.o: src/%.cpp src/*.h
	@mkdir -p build/obj
	$(CXX) $(CXXFLAGS) -c $< -o $@

build/flaxc: $(OBJS) src/main.cpp
	$(CXX) $(CXXFLAGS) src/main.cpp $(OBJS) -o $@

unit: build/flaxc
	$(CXX) $(CXXFLAGS) -Isrc tests/unit/unit_tests.cpp $(OBJS) -o build/unit_tests && ./build/unit_tests

clean:
	rm -rf build

.PHONY: all unit clean
