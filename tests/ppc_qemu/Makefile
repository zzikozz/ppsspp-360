# xsdk + qemu-ppc64abi32 harness for Common/PPCEmitter.h.
#
# powerpc-xsdk-elf with -mcall-xsdk emits Xenon's 64-bit-ISA / 32-bit-ABI frames, and
# qemu-ppc64abi32 (QEMU 4.2, the last release with that target) runs the ELF32 image on a
# 64-bit CPU. Every emitted block is flushed and executed, so this checks encodings, the
# Xenon frame and the helper-call path on a Windows machine with no 360 attached.
#
# Run from WSL:  make run
# The toolchain is expected at $(HOME)/xsdk-gcc; override XSDK/QEMU as needed.

XSDK ?= $(HOME)/xsdk-gcc
CXX := $(XSDK)/bin/powerpc-xsdk-elf-g++
CC := $(XSDK)/bin/powerpc-xsdk-elf-gcc

REPO_ROOT := ../..

QEMU ?= $(HOME)/qemu42/out/usr/bin/qemu-ppc64abi32-static -cpu power7

CXXFLAGS := -std=c++17 -O2 -g -mcall-xsdk -fno-exceptions -fno-rtti -Wall -Wextra \
	-I$(REPO_ROOT)
CFLAGS := -O2 -g -mcall-xsdk -Wall -Wextra
LDFLAGS := -mcall-xsdk -static -nostartfiles -Wl,-e,_start

OBJS := host.o emitter_test.o shim.o start.o

all: emitter_test

emitter_test: $(OBJS)
	$(CXX) $(OBJS) $(LDFLAGS) -o $@

host.o: host.cpp host.h
	$(CXX) $(CXXFLAGS) -c $< -o $@

emitter_test.o: emitter_test.cpp host.h $(REPO_ROOT)/Common/PPCEmitter.h
	$(CXX) $(CXXFLAGS) -c $< -o $@

shim.o: shim.c
	$(CC) $(CFLAGS) -c $< -o $@

start.o: start.S
	$(CC) $(CFLAGS) -c $< -o $@

run: emitter_test
	$(QEMU) ./emitter_test

clean:
	rm -f $(OBJS) emitter_test

.PHONY: all run clean
