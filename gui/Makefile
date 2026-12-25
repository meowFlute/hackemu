# SDL2 is found with sdl2-config (Linux: libsdl2-dev, macOS: brew install sdl2,
# Windows: MSYS2 with mingw-w64-SDL2), or in vendor/ if the headers are there and
# only the library is installed.
CC       ?= gcc
CFLAGS   ?= -O2 -g -std=c11 -Wall -Wextra
EMU       = ../emulator
VERSION  ?= $(shell cat ../VERSION)
CPPFLAGS += -I$(EMU) -D_POSIX_C_SOURCE=200809L -DVERSION='"$(VERSION)"'

ifneq ($(shell sdl2-config --version 2>/dev/null),)
SDL_CFLAGS := $(shell sdl2-config --cflags)
SDL_LIBS   := $(shell sdl2-config --libs)
else ifneq ($(wildcard vendor/include/SDL2/SDL.h),)
SDL_CFLAGS := -Ivendor/include/SDL2 -Ivendor/include
SDL_LIBS   := -l:libSDL2-2.0.so.0
else ifneq ($(MAKECMDGOALS),clean)
$(error SDL2 not found; install its development package, such as libsdl2-dev)
endif

CORE = hack.o hackmap.o hackelf.o hackvar.o
OBJS = main.o diagrams.o chips.o gfx.o pad.o $(CORE)

all: hackgui

hackgui: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(SDL_LIBS) -lm

vpath %.c $(EMU)
%.o: %.c $(wildcard *.h) $(wildcard $(EMU)/*.h)
	$(CC) $(CPPFLAGS) $(SDL_CFLAGS) $(CFLAGS) -c -o $@ $<

test: hackgui
	python3 tests/test_gui.py

flags:
	@echo $(SDL_CFLAGS) $(SDL_LIBS)

clean:
	rm -f hackgui *.o

.PHONY: all test flags clean
