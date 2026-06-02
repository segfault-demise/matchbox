# MatchBox -- build
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Iinclude
SAN       = -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude

LIB_SRC = src/types.cpp src/order_book.cpp src/exchange.cpp src/simulator.cpp
BIN     = build

.PHONY: all demo sim test asan clean run-demo run-sim

all: $(BIN)/demo $(BIN)/sim $(BIN)/test $(BIN)/replay

$(BIN):
	@mkdir -p $(BIN)

$(BIN)/demo: $(LIB_SRC) apps/demo.cpp | $(BIN)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BIN)/sim: $(LIB_SRC) apps/sim.cpp | $(BIN)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BIN)/replay: $(LIB_SRC) apps/replay.cpp | $(BIN)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BIN)/test: $(LIB_SRC) tests/test_main.cpp | $(BIN)
	$(CXX) $(CXXFLAGS) $^ -o $@

# Build + run the test suite under AddressSanitizer + UBSan.
asan: | $(BIN)
	$(CXX) $(SAN) $(LIB_SRC) tests/test_main.cpp -o $(BIN)/test_asan
	./$(BIN)/test_asan

test: $(BIN)/test
	./$(BIN)/test

demo: $(BIN)/demo
sim:  $(BIN)/sim

run-demo: $(BIN)/demo
	./$(BIN)/demo

run-sim: $(BIN)/sim
	./$(BIN)/sim

clean:
	rm -rf $(BIN)
