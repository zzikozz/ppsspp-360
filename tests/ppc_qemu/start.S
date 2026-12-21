.text
.globl _start
_start:
	/* Linux PPC entry: argc at 0(r1), argv pointer array at 4(r1) */
	lwz 3,0(1)
	addi 4,1,4
	/* Preserve argc/argv across CRT init (C++ globals + environ need it). */
	mr 30,3
	mr 31,4
	bl __libc_init_array
	/* The ABI wants a 16-byte aligned stack (LVX/STVX fault otherwise); the
	   process entry qemu gives us is only 8-aligned. argc/argv are safe in
	   r30/r31, and the argument area stays above the aligned r1. */
	clrrwi 1,1,4
	mr 3,30
	mr 4,31
	bl main
	li 0,1
	sc

.globl sys_write
sys_write:
	li 0, 4
	sc
	blr

.globl sys_exit
sys_exit:
	li 0, 1
	sc
	blr

.globl sys_mmap2
sys_mmap2:
	li 0, 192
	sc
	blr

.globl sys_read
sys_read:
	li 0, 3
	sc
	blr

.globl sys_open
sys_open:
	li 0, 5
	sc
	blr

.globl sys_close
sys_close:
	li 0, 6
	sc
	blr

.globl sys_lseek
sys_lseek:
	li 0, 19
	sc
	blr

.globl sys_fstat
sys_fstat:
	li 0, 108
	sc
	blr

.globl sys_mkdir
sys_mkdir:
	li 0, 39
	sc
	blr
