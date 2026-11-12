CXX ?= c++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Wconversion -Werror -Iinclude
HEADERS := $(wildcard include/lob/*.hpp) tests/check.hpp

all: build/test_book build/fuzz build/bench build/replay

build/%: tests/%.cpp $(HEADERS) | build
	$(CXX) $(CXXFLAGS) $< -o $@

build/%: src/%.cpp $(HEADERS) | build
	$(CXX) $(CXXFLAGS) $< -o $@

build:
	mkdir -p build

test: build/test_book build/fuzz
	./build/test_book
	./build/fuzz 300000 1 2 3

# address and undefined behaviour sanitizers over the unit tests and a shorter fuzz run
sanitize: | build
	$(CXX) $(CXXFLAGS) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all tests/test_book.cpp -o build/test_book_san
	$(CXX) $(CXXFLAGS) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all tests/fuzz.cpp -o build/fuzz_san
	./build/test_book_san
	./build/fuzz_san 100000 1 2

bench: build/bench
	./build/bench

clean:
	rm -rf build

.PHONY: all test sanitize bench clean
