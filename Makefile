CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes \
           -Wmissing-prototypes -Werror -D_GNU_SOURCE
LDFLAGS ?=

BUILD ?= build
BIN   ?= myshell

SRC := $(wildcard src/*.c)
OBJ := $(SRC:src/%.c=$(BUILD)/%.o)
DEP := $(OBJ:.o=.d)

.PHONY: all clean test asan check

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(OBJ) -o $@ $(LDFLAGS)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

-include $(DEP)

test: $(BIN)
	./tests/run_tests.sh ./$(BIN)
	python3 tests/test_interactive.py ./$(BIN)

# Build with AddressSanitizer + UndefinedBehaviorSanitizer (into a separate
# directory and binary, so it never mixes with the normal build) and run
# both suites against it.
asan:
	$(MAKE) BUILD=build-asan BIN=myshell-asan \
	        CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
	        LDFLAGS="-fsanitize=address,undefined"
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	        ./tests/run_tests.sh ./myshell-asan
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	        python3 tests/test_interactive.py ./myshell-asan

check: test

clean:
	rm -rf build build-asan myshell myshell-asan
