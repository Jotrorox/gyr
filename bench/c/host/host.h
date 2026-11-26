/* Bare Linux on AArch64 for bench/size.sh's AArch64 column (Phase 4 task
 * 79), and on x86-64 for its x86-64 column (task 69): no libc, the system calls as Mote's linux-aarch64 manifest makes
 * them (svc #0, the number in x8, the result in x0), and a _start that
 * calls the program and ends in exit_group with its u8, as Mote's _start
 * ends (docs/host.md §10). Built with clang -Os --target=aarch64-linux-gnu
 * -ffreestanding -nostdlib and linked by ld.lld; bench/size.sh counts
 * .text, .rodata and .data, as it counts Mote's text, rodata and data. */
#ifndef BENCH_HOST_H
#define BENCH_HOST_H

#if defined(__x86_64__)
/* Linux on x86-64 (bench/size.sh's x86-64 column, task 69): syscall, the
 * number in rax, the arguments in rdi, rsi, rdx, as Mote's linux-x86_64
 * manifest makes them */
#define SYS_READ 0
#define SYS_WRITE 1
#define SYS_EXIT_GROUP 231

static inline long sys3(long n, long a, long b, long c)
{
	long r;
	__asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
	return r;
}
#else
#define SYS_READ 63
#define SYS_WRITE 64
#define SYS_EXIT_GROUP 94

static inline long sys3(long n, long a, long b, long c)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
	return x0;
}
#endif

static inline long sys_write(int fd, const void *buf, unsigned long n)
{
	return sys3(SYS_WRITE, fd, (long)buf, (long)n);
}

static inline long sys_read(int fd, void *buf, unsigned long n)
{
	return sys3(SYS_READ, fd, (long)buf, (long)n);
}

static unsigned char program(void);

void _start(void) __attribute__((noreturn));
void _start(void)
{
	sys3(SYS_EXIT_GROUP, program(), 0, 0);
	__builtin_trap();
}

#endif
