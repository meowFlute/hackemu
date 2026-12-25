# HACKCC names the directory of the hackcc repository, which has the assembler
# and compiler that the tests use. It is found beside this one, too.
HACKCC ?= $(abspath ../hackcc)
export HACKCC

all:
	$(MAKE) -C emulator
	$(MAKE) -C gui

test: all
	$(MAKE) -C emulator test
	$(MAKE) -C gui test

clean:
	$(MAKE) -C emulator clean
	$(MAKE) -C gui clean

.PHONY: all test clean
