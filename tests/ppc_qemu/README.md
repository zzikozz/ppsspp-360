# QEMU-PPC harness

Runs real emitted PowerPC on the Windows host, with no console attached.

The image is built for the Xenon toolchain (`powerpc-xsdk-elf-*`, `-mcall-xsdk`) and executed
by `qemu-ppc64abi32 -cpu power7`, the one QEMU configuration that runs an ELF32 binary on a
64-bit PowerPC core with AltiVec (the `970` model has no VMX, so the VMX tests trap there).
That is the same ABI the Xbox 360 build uses, so an encoding, a frame or
a helper call that works here works on the console:

- `-mcall-xsdk` selects the Xenon calling convention: 8-byte argument slots, a frame whose
  LR save slot is at `4(r1)` of the *caller*, and `r14`-`r31`/`f14`-`f31` callee-saved.
- `-mcpu=cell` is implied by the toolchain; the 64-bit rotate/shift instructions (`sldi`,
  `rldicl`, ...) are available, and `qemu-ppc64abi32` executes them.

`Common/PPCEmitter.h` is the shared encoder. `emitter_test.cpp` emits a block, flushes it and
calls it through a C++ function pointer, so the test observes the CPU's result rather than
just the bytes. It covers arithmetic, loads and stores, signed compares, 64-bit shifts,
`lwarx`/`stwcx.`, the Xenon call frame, a 64-bit argument into a helper, the 9th stack
argument, and patching code in place.

## Running

From a WSL Ubuntu shell with the toolchain in `~/xsdk-gcc`:

```sh
cd tests/ppc_qemu
make run
```

The Makefile looks for QEMU at `$(HOME)/qemu42/out/usr/bin/qemu-ppc64abi32-static`. QEMU 4.2
is required: newer `qemu-ppc` only implements 32-bit cores and faults on the 64-bit
instructions, and `qemu-ppc64` only loads ELF64 images. The 4.2 `qemu-user-static` package can
be extracted with `dpkg-deb -x` (see the reference copy of this harness in azahar-360).

`start.S` and `shim.c` provide the Linux process around the console-ABI code: raw `sc`
syscalls for write/read/mmap, an executable `mmap` pool, and the CRT symbols that
`-nostartfiles` leaves undefined.
