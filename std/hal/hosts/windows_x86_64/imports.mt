// Windows x86-64 DLL import table and typed boundary wrappers.
// On Windows, user binaries cross into the OS through PE32+ IAT imports from
// kernel32.dll, ntdll.dll, and ws2_32.dll rather than raw syscall numbers.

use hal.host.{Errno, Fd, Import, MapFlags, Prot}

pub const KERNEL32: Str = "kernel32.dll"
pub const NTDLL: Str = "ntdll.dll"
pub const WS2_32: Str = "ws2_32.dll"

pub const IMPORTS: [Import; 52] = [
    // kernel32.dll — process, console, and file I/O
    Import { name: "ExitProcess", lib: KERNEL32, symbol: "ExitProcess", args: 1 },
    Import { name: "GetStdHandle", lib: KERNEL32, symbol: "GetStdHandle", args: 1 },
    Import { name: "WriteFile", lib: KERNEL32, symbol: "WriteFile", args: 5 },
    Import { name: "ReadFile", lib: KERNEL32, symbol: "ReadFile", args: 5 },
    Import { name: "CreateFileA", lib: KERNEL32, symbol: "CreateFileA", args: 7 },
    Import { name: "CloseHandle", lib: KERNEL32, symbol: "CloseHandle", args: 1 },
    Import { name: "SetFilePointerEx", lib: KERNEL32, symbol: "SetFilePointerEx", args: 4 },
    Import { name: "GetFileInformationByHandle", lib: KERNEL32, symbol: "GetFileInformationByHandle", args: 2 },
    Import { name: "DeleteFileA", lib: KERNEL32, symbol: "DeleteFileA", args: 1 },
    Import { name: "CreateDirectoryA", lib: KERNEL32, symbol: "CreateDirectoryA", args: 2 },
    // kernel32.dll — virtual memory
    Import { name: "VirtualAlloc", lib: KERNEL32, symbol: "VirtualAlloc", args: 4 },
    Import { name: "VirtualFree", lib: KERNEL32, symbol: "VirtualFree", args: 3 },
    Import { name: "VirtualProtect", lib: KERNEL32, symbol: "VirtualProtect", args: 4 },
    // kernel32.dll — I/O Completion Ports (IOCP)
    Import { name: "CreateIoCompletionPort", lib: KERNEL32, symbol: "CreateIoCompletionPort", args: 4 },
    Import { name: "GetQueuedCompletionStatus", lib: KERNEL32, symbol: "GetQueuedCompletionStatus", args: 5 },
    Import { name: "PostQueuedCompletionStatus", lib: KERNEL32, symbol: "PostQueuedCompletionStatus", args: 4 },
    // kernel32.dll — threads, synchronization, and console control
    Import { name: "CreateThread", lib: KERNEL32, symbol: "CreateThread", args: 6 },
    Import { name: "WaitForSingleObject", lib: KERNEL32, symbol: "WaitForSingleObject", args: 2 },
    Import { name: "GetCurrentThreadId", lib: KERNEL32, symbol: "GetCurrentThreadId", args: 0 },
    Import { name: "GetCurrentProcessId", lib: KERNEL32, symbol: "GetCurrentProcessId", args: 0 },
    Import { name: "SetConsoleCtrlHandler", lib: KERNEL32, symbol: "SetConsoleCtrlHandler", args: 2 },
    // kernel32.dll — clocks, timers, and errors
    Import { name: "QueryPerformanceCounter", lib: KERNEL32, symbol: "QueryPerformanceCounter", args: 1 },
    Import { name: "QueryPerformanceFrequency", lib: KERNEL32, symbol: "QueryPerformanceFrequency", args: 1 },
    Import { name: "Sleep", lib: KERNEL32, symbol: "Sleep", args: 1 },
    Import { name: "GetLastError", lib: KERNEL32, symbol: "GetLastError", args: 0 },
    // kernel32.dll — environment, processes, pipes, and directory traversal
    Import { name: "GetEnvironmentVariableA", lib: KERNEL32, symbol: "GetEnvironmentVariableA", args: 3 },
    Import { name: "GetCommandLineA", lib: KERNEL32, symbol: "GetCommandLineA", args: 0 },
    Import { name: "CreateProcessA", lib: KERNEL32, symbol: "CreateProcessA", args: 10 },
    Import { name: "CreatePipe", lib: KERNEL32, symbol: "CreatePipe", args: 4 },
    Import { name: "FindFirstFileA", lib: KERNEL32, symbol: "FindFirstFileA", args: 2 },
    Import { name: "FindNextFileA", lib: KERNEL32, symbol: "FindNextFileA", args: 2 },
    Import { name: "FindClose", lib: KERNEL32, symbol: "FindClose", args: 1 },
    Import { name: "GetSystemInfo", lib: KERNEL32, symbol: "GetSystemInfo", args: 1 },
    // ntdll.dll — runtime unwind, context capture, and system info
    Import { name: "RtlCaptureContext", lib: NTDLL, symbol: "RtlCaptureContext", args: 1 },
    Import { name: "NtQuerySystemInformation", lib: NTDLL, symbol: "NtQuerySystemInformation", args: 4 },
    Import { name: "RtlAddFunctionTable", lib: NTDLL, symbol: "RtlAddFunctionTable", args: 3 },
    Import { name: "RtlDeleteFunctionTable", lib: NTDLL, symbol: "RtlDeleteFunctionTable", args: 1 },
    // ws2_32.dll — Winsock2 networking
    Import { name: "WSAStartup", lib: WS2_32, symbol: "WSAStartup", args: 2 },
    Import { name: "WSACleanup", lib: WS2_32, symbol: "WSACleanup", args: 0 },
    Import { name: "WSAGetLastError", lib: WS2_32, symbol: "WSAGetLastError", args: 0 },
    Import { name: "socket", lib: WS2_32, symbol: "socket", args: 3 },
    Import { name: "bind", lib: WS2_32, symbol: "bind", args: 3 },
    Import { name: "listen", lib: WS2_32, symbol: "listen", args: 2 },
    Import { name: "accept", lib: WS2_32, symbol: "accept", args: 3 },
    Import { name: "connect", lib: WS2_32, symbol: "connect", args: 3 },
    Import { name: "send", lib: WS2_32, symbol: "send", args: 4 },
    Import { name: "recv", lib: WS2_32, symbol: "recv", args: 4 },
    Import { name: "sendto", lib: WS2_32, symbol: "sendto", args: 6 },
    Import { name: "recvfrom", lib: WS2_32, symbol: "recvfrom", args: 6 },
    Import { name: "setsockopt", lib: WS2_32, symbol: "setsockopt", args: 5 },
    Import { name: "shutdown", lib: WS2_32, symbol: "shutdown", args: 2 },
    Import { name: "closesocket", lib: WS2_32, symbol: "closesocket", args: 1 },
]

// Typed Win32 boundary wrappers. Lowered by the x86-64 PE32+ backend to
// indirect IAT calls (`call [rip + iat_slot]`) into kernel32.dll / ws2_32.dll.
#[intrinsic] pub fn sys_read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_write(fd: &Fd, buf: &[u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_close(fd: Fd) -> Result<u32, Errno>
#[intrinsic] pub fn sys_virtual_alloc(addr: usize, len: usize, flags: MapFlags, prot: Prot) -> Result<usize, Errno>
#[intrinsic] pub fn sys_virtual_free(addr: usize, len: usize, flags: MapFlags) -> Result<u32, Errno>
#[intrinsic] pub fn sys_virtual_protect(addr: usize, len: usize, prot: Prot) -> Result<u32, Errno>
#[intrinsic] pub fn sys_iocp_create(threads: u32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_socket(domain: i32, kind: i32, proto: i32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_listen(fd: &Fd, backlog: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_shutdown(fd: &Fd, how: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getpid() -> i32
#[intrinsic] pub fn sys_sleep(ms: u32)
#[intrinsic] pub fn sys_exit(code: i32)
