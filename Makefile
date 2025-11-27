# LifeCRM Makefile
# NASA Rule 10: Compile with all warnings, treat as errors

CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -pedantic -Wshadow -Wstrict-prototypes \
         -Wmissing-prototypes -Wconversion -Wno-sign-conversion \
         -I include -I src
LDFLAGS = -lsqlite3 -lpthread -lssl -lcrypto -lsodium

# Source files
SRC_DIRS = src src/core src/http src/db src/domain src/handlers src/render src/util src/feeds src/auth
SRCS = $(foreach dir,$(SRC_DIRS),$(wildcard $(dir)/*.c))
OBJS = $(SRCS:.c=.o)

# Test files
TEST_SRCS = $(wildcard tests/*.c)
TEST_OBJS = $(TEST_SRCS:.c=.o)

# Binary names
TARGET = lifecrm
TEST_TARGET = test_lifecrm

# Debug build (default)
DEBUG_FLAGS = -g -O0 -DDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer

# Release build
RELEASE_FLAGS = -O3 -DNDEBUG -march=native -flto -ffunction-sections -fdata-sections
RELEASE_LDFLAGS = -Wl,--gc-sections

.PHONY: all debug release test clean analyze bench install help

# Default target
all: debug

# Debug build with sanitizers
debug: CFLAGS += $(DEBUG_FLAGS)
debug: LDFLAGS += -fsanitize=address,undefined
debug: $(TARGET)

# Optimized release build
release: CFLAGS += $(RELEASE_FLAGS)
release: LDFLAGS += $(RELEASE_LDFLAGS)
release: $(TARGET)

# Multi-threaded debug build
threaded: CFLAGS += $(DEBUG_FLAGS) -DCRM_THREADING_ENABLED=1
threaded: LDFLAGS += -fsanitize=address,undefined
threaded: $(TARGET)

# Multi-threaded release build
threaded-release: CFLAGS += $(RELEASE_FLAGS) -DCRM_THREADING_ENABLED=1
threaded-release: LDFLAGS += $(RELEASE_LDFLAGS)
threaded-release: $(TARGET)

# Link target
$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

# Compile source files
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# Build and run tests
test: CFLAGS += $(DEBUG_FLAGS)
test: LDFLAGS += -fsanitize=address,undefined
test: $(TEST_TARGET)
	./$(TEST_TARGET)

$(TEST_TARGET): $(TEST_OBJS) $(filter-out src/main.o,$(OBJS))
	$(CC) $^ -o $@ $(LDFLAGS)

# Static analysis
analyze:
	@echo "=== Running cppcheck ==="
	cppcheck --enable=all --error-exitcode=1 \
		--suppress=missingIncludeSystem \
		--inline-suppr \
		-I include -I src \
		src/
	@echo "=== Running scan-build ==="
	scan-build --status-bugs make clean all

# Memory check with valgrind
memcheck: debug
	valgrind --leak-check=full --show-leak-kinds=all \
		--track-origins=yes --error-exitcode=1 \
		./$(TARGET) --help

# Benchmarks
bench: release
	@echo "=== Running benchmarks ==="
	./scripts/bench.sh

# Install (to /usr/local/bin by default)
PREFIX ?= /usr/local
install: release
	install -d $(PREFIX)/bin
	install -m 755 $(TARGET) $(PREFIX)/bin/

# Clean build artifacts
clean:
	rm -f $(OBJS) $(TEST_OBJS) $(TARGET) $(TEST_TARGET)
	rm -f $(OBJS:.o=.d) $(TEST_OBJS:.o=.d)

# Generate compile_commands.json for IDE support
compile_commands:
	bear -- make clean all

# Help
help:
	@echo "LifeCRM Build System"
	@echo ""
	@echo "Targets:"
	@echo "  all             - Build debug version (default)"
	@echo "  debug           - Build with debug symbols and sanitizers"
	@echo "  release         - Build optimized version"
	@echo "  threaded        - Build multi-threaded debug version"
	@echo "  threaded-release - Build multi-threaded optimized version"
	@echo "  test            - Build and run tests"
	@echo "  analyze         - Run static analysis (cppcheck, scan-build)"
	@echo "  memcheck        - Run with valgrind"
	@echo "  bench           - Run benchmarks"
	@echo "  clean           - Remove build artifacts"
	@echo "  install         - Install to PREFIX (default: /usr/local)"
	@echo ""
	@echo "Variables:"
	@echo "  CC         - Compiler (default: gcc)"
	@echo "  PREFIX     - Install prefix (default: /usr/local)"

# Dependencies (auto-generated)
-include $(OBJS:.o=.d)
-include $(TEST_OBJS:.o=.d)

# Generate dependency files
%.d: %.c
	@$(CC) $(CFLAGS) -MM -MT $(@:.d=.o) $< > $@
