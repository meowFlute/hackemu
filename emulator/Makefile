CC      ?= gcc
CFLAGS  ?= -O2 -g -std=c11 -Wall -Wextra
# the repository with the assembler and compiler, for the tests
HACKCC  ?= $(abspath ../../hackcc)
HACKASM ?= $(HACKCC)/scripts/hackasm.py
export HACKCC

all: hackemu hackdbg

# reading debug maps, also those in ELF files
MAP = hackmap.o hackelf.o hackvar.o

hackemu: hackemu.o hack.o $(MAP)
	$(CC) $(CFLAGS) -o $@ $^ -lm

hackdbg: hackdbg.o hack.o $(MAP)
	$(CC) $(CFLAGS) -o $@ $^ -lncursesw -lm

%.o: %.c hack.h hackmap.h hackvar.h hackelf.h
	$(CC) $(CFLAGS) -c -o $@ $<

TESTFLAGS ?=

test: all
	HACKASM=$(HACKASM) python3 -m unittest discover -s tests $(TESTFLAGS)

clean:
	rm -f hackemu hackdbg *.o

.PHONY: all test clean
