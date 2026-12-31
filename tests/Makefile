# Host regression tests for snake.c (no Xilinx tools needed).
#   make -C tests test   build and run the tests (plain, then ASan/UBSan)
#
# snake.c includes Xilinx and Digilent driver headers that are not part of
# this repository, and no host stand-ins for them are kept here either.
# STUBS_DIR names a directory outside the repository that provides them:
#   make -C tests test STUBS_DIR=/path/to/stubs
# A relative STUBS_DIR is resolved from this directory. The headers only have
# to declare what snake.c and test_snake.c use: the u8/u16/u32 types,
# XST_SUCCESS/XST_FAILURE, the XPAR_* names used in snake.c, the XGpio,
# PmodJSTK2 and PmodOLEDrgb types and the driver functions called there.

STUBS_DIR ?= ../../FPGA-Snake-stubs
SRC       := ../snake.c
BUILD     := build

# Every header snake.c includes that is not in the C library.
STUB_HEADERS := PmodJSTK2.h PmodOLEDrgb.h bitmap.h sleep.h xgpio.h \
                xil_cache.h xil_printf.h xparameters.h

CFLAGS_TEST := -std=c11 -g -Wall -Wextra -I$(STUBS_DIR)
DEPS        := test_snake.c $(SRC) Makefile $(wildcard $(STUBS_DIR)/*.h)

.PHONY: all test clean check-stubs

all: test

# Fail early with one clear line instead of a compiler error per header.
check-stubs:
	@for h in $(STUB_HEADERS); do \
	    if [ ! -f "$(STUBS_DIR)/$$h" ]; then \
	        echo "error: $(STUBS_DIR)/$$h not found; set STUBS_DIR to the directory with the driver stub headers" >&2; \
	        exit 1; \
	    fi; \
	done

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_snake: $(DEPS) | $(BUILD) check-stubs
	$(CC) $(CFLAGS_TEST) -O2 test_snake.c -o $@

$(BUILD)/test_snake_san: $(DEPS) | $(BUILD) check-stubs
	$(CC) $(CFLAGS_TEST) -O1 -fsanitize=address,undefined \
	    -fno-sanitize-recover=all test_snake.c -o $@

test: $(BUILD)/test_snake $(BUILD)/test_snake_san
	./$(BUILD)/test_snake
	./$(BUILD)/test_snake_san

clean:
	rm -rf $(BUILD)
