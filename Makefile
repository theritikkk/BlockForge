# ==============================================================================
# BlockForge: A High-Performance Linux Storage and Block I/O Engine
# GNU Makefile
# ==============================================================================

CC ?= gcc
AR ?= ar
RM := rm -rf

# Directory Layout
SRC_DIR        := src
INC_DIR        := include
TEST_DIR       := tests
BENCH_DIR      := benchmarks
TOOL_DIR       := tools
BUILD_ROOT     := build
BIN_DIR        := bin

# Default to debug mode if not specified
BUILD_TYPE     ?= debug

# Compilation Flags
# -std=c17:             Enforce ISO/IEC 9899:2018 standard
# -D_GNU_SOURCE:        Enable POSIX/Linux extensions (O_DIRECT, sync_file_range, etc.)
# -Wall -Wextra:        Broad baseline diagnostic warnings
# -Wpedantic:           Strict adherence to ISO C standard
# -Wconversion:         Warn on implicit conversions that may alter value/sign
# -Wsign-conversion:    Warn on dangerous implicit signed/unsigned conversions
# -Wshadow:             Warn when a local variable shadows an outer variable
# -Wstrict-prototypes:  Enforce explicit (void) for zero-arg functions
# -Wmissing-prototypes: Ensure all global functions have prior header declarations
# -Wpointer-arith:      Flag pointer arithmetic on void* or function pointers
# -Wwrite-strings:      Treat string literals as const char*
# -Werror:              Treat all warnings as fatal errors
BASE_CFLAGS    := -std=c17 -D_GNU_SOURCE -pthread \
                  -Wall -Wextra -Wpedantic \
                  -Wconversion -Wsign-conversion \
                  -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
                  -Wpointer-arith -Wwrite-strings \
                  -Werror

INCLUDES       := -I$(INC_DIR) -I$(TEST_DIR)

# Configuration Profiles
ifeq ($(BUILD_TYPE),release)
    CONFIG_CFLAGS := -O2 -DNDEBUG
    CONFIG_LDFLAGS :=
else ifeq ($(BUILD_TYPE),asan)
    CONFIG_CFLAGS := -O0 -g3 -DDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer
    CONFIG_LDFLAGS := -fsanitize=address,undefined
else ifeq ($(BUILD_TYPE),tsan)
    CONFIG_CFLAGS := -O0 -g3 -DDEBUG -fsanitize=thread -fno-omit-frame-pointer
    CONFIG_LDFLAGS := -fsanitize=thread
else ifeq ($(BUILD_TYPE),ubsan)
    CONFIG_CFLAGS := -O0 -g3 -DDEBUG -fsanitize=undefined -fno-omit-frame-pointer
    CONFIG_LDFLAGS := -fsanitize=undefined
else
    # Default: debug
    BUILD_TYPE    := debug
    CONFIG_CFLAGS := -O0 -g3 -DDEBUG -fno-omit-frame-pointer
    CONFIG_LDFLAGS :=
endif

CFLAGS   := $(BASE_CFLAGS) $(CONFIG_CFLAGS) $(CFLAGS)
LDFLAGS  := $(CONFIG_LDFLAGS) -pthread $(LDFLAGS)

BUILD_DIR := $(BUILD_ROOT)/$(BUILD_TYPE)

# Source and Object Discovery
ALL_SRCS  := $(wildcard $(SRC_DIR)/*/*.c)
ALL_OBJS  := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(ALL_SRCS))
DEPS      := $(ALL_OBJS:.o=.d)

# Library Target
LIB_TARGET := $(BIN_DIR)/libblockforge.a

# Test Discovery
TEST_SRCS := $(wildcard $(TEST_DIR)/unit/*.c)
TEST_BINS := $(patsubst $(TEST_DIR)/unit/%.c,$(BIN_DIR)/%,$(TEST_SRCS))

# Benchmark Discovery
BENCH_SRCS := $(wildcard $(BENCH_DIR)/*.c)
BENCH_BINS := $(patsubst $(BENCH_DIR)/%.c,$(BIN_DIR)/%,$(BENCH_SRCS))

# Tool Discovery
TOOL_SRCS  := $(wildcard $(TOOL_DIR)/*.c)
TOOL_BINS  := $(patsubst $(TOOL_DIR)/%.c,$(BIN_DIR)/%,$(TOOL_SRCS))

# ==============================================================================
# Targets
# ==============================================================================

.PHONY: all debug release asan tsan ubsan test bench lab clean format check help

all: debug

debug:
	@$(MAKE) BUILD_TYPE=debug build_all

release:
	@$(MAKE) BUILD_TYPE=release build_all

asan:
	@$(MAKE) BUILD_TYPE=asan build_all

tsan:
	@$(MAKE) BUILD_TYPE=tsan build_all

ubsan:
	@$(MAKE) BUILD_TYPE=ubsan build_all

build_all: $(LIB_TARGET) $(TEST_BINS) $(TOOL_BINS)

# Compile C source files to objects with dependency generation (-MMD -MP)
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

# Build static library archive
$(LIB_TARGET): $(ALL_OBJS)
	@mkdir -p $(BIN_DIR)
	$(AR) rcs $@ $^

# Build unit tests
$(BIN_DIR)/test_%: $(TEST_DIR)/unit/test_%.c $(LIB_TARGET)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) $< $(LIB_TARGET) $(LDFLAGS) -o $@

# Build benchmarks
$(BIN_DIR)/bench_%: $(BENCH_DIR)/bench_%.c $(LIB_TARGET)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) $< $(LIB_TARGET) $(LDFLAGS) -o $@

# Build tools
$(BIN_DIR)/bf_%: $(TOOL_DIR)/bf_%.c $(LIB_TARGET)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) $< $(LIB_TARGET) $(LDFLAGS) -o $@

# Run all unit tests
test: build_all
	@echo "\n>>> Running BlockForge Test Suites ($(BUILD_TYPE)) <<<\n"
	@for t in $(TEST_BINS); do \
		echo "Running $$t..."; \
		$$t || exit 1; \
	done
	@echo "\n>>> All tests passed successfully! <<<\n"

# Run all benchmarks
bench: release $(BENCH_BINS)
	@echo "\n>>> Running BlockForge Benchmarks <<<\n"
	@for b in $(BENCH_BINS); do \
		echo "Executing $$b..."; \
		$$b || exit 1; \
	done

# Run Performance Lab
lab: release $(BIN_DIR)/bench_perf_lab
	@echo "\n>>> Running BlockForge Performance Lab <<<\n"
	@$(BIN_DIR)/bench_perf_lab --quick

# Clean build artifacts
clean:
	@echo "Cleaning build artifacts..."
	$(RM) $(BUILD_ROOT) $(BIN_DIR) *.img *.log

# Format code using clang-format
format:
	@echo "Formatting source files with clang-format..."
	@find $(SRC_DIR) $(INC_DIR) $(TEST_DIR) \( -name "*.c" -o -name "*.h" \) -print0 | xargs -0 clang-format -i

# Static analysis with cppcheck
check:
	@echo "Running cppcheck static analysis..."
	@if command -v cppcheck > /dev/null 2>&1; then \
		cppcheck --enable=warning,performance,portability --suppress=missingIncludeSystem \
			--error-exitcode=1 --quiet -I$(INC_DIR) $(INC_DIR) $(SRC_DIR); \
	else \
		echo "cppcheck not installed, skipping."; \
	fi

help:
	@echo "BlockForge Build System"
	@echo "Targets:"
	@echo "  make debug    - Build with debug symbols and no optimizations (-O0 -g3)"
	@echo "  make release  - Build with optimizations (-O2)"
	@echo "  make asan     - Build with AddressSanitizer and UndefinedBehaviorSanitizer"
	@echo "  make tsan     - Build with ThreadSanitizer"
	@echo "  make test     - Build and execute all test suites"
	@echo "  make format   - Run clang-format on all C and header files"
	@echo "  make check    - Run cppcheck static analyzer"
	@echo "  make clean    - Remove build artifacts and temporary files"

# Include header dependency files
-include $(DEPS)
