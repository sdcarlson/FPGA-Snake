# Host lint for snake.c (no Xilinx tools needed).
#   make -C lint lint   compiler warnings as errors (gcc and clang) plus cppcheck
#   make -C lint test   run the regression tests in ../tests
#   make -C lint all    both
#
# snake.c includes Xilinx and Digilent driver headers that are not part of
# this repository. STUBS_DIR names a directory outside the repository with
# host stand-ins for them, see ../tests/Makefile:
#   make -C lint lint STUBS_DIR=/path/to/stubs

STUBS_DIR ?= ../../FPGA-Snake-stubs
SRC     := ../snake.c
STUBS   := -I$(STUBS_DIR)
WARN    := -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes \
           -Wmissing-prototypes -Wwrite-strings -Wtype-limits -Wswitch-default \
           -Wswitch-enum -Wundef -Werror
BUILD   := build

.PHONY: all lint test clean check-stubs

all: lint test

check-stubs:
	$(MAKE) -C ../tests check-stubs STUBS_DIR='$(STUBS_DIR)'

$(BUILD):
	mkdir -p $(BUILD)

# normalCheckLevelMaxBranches is an informational note that cppcheck (seen on
# 2.17.1) prints when it limits branch analysis. It is not a finding, but
# --error-exitcode=1 turns it into a failure unless it is suppressed.
lint: check-stubs | $(BUILD)
	gcc $(WARN) -O0 $(STUBS) -c $(SRC) -o $(BUILD)/snake_gcc_O0.o
	gcc $(WARN) -O2 -Wmaybe-uninitialized -Warray-bounds=2 $(STUBS) -c $(SRC) -o $(BUILD)/snake_gcc_O2.o
	clang $(WARN) -O2 -Wunreachable-code -Wtautological-compare $(STUBS) -c $(SRC) -o $(BUILD)/snake_clang_O2.o
	cppcheck --quiet --error-exitcode=1 --enable=warning,style,performance,portability \
	    --inline-suppr --suppress=missingIncludeSystem --suppress=unusedFunction \
	    --suppress=normalCheckLevelMaxBranches \
	    --std=c11 $(STUBS) $(SRC)

test:
	$(MAKE) -C ../tests test STUBS_DIR='$(STUBS_DIR)'

clean:
	rm -rf $(BUILD)
	$(MAKE) -C ../tests clean
