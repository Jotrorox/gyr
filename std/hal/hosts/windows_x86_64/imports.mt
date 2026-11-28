// Windows x86-64's boundary (docs/windows.md §3): the DLL imports a
// program's IAT binds (kernel32.dll, ntdll.dll, ws2_32.dll and the
// documented API set of WaitOnAddress), each called with the Win64
// convention through its IAT slot (docs/windows.md §2), and the typed
// wrappers std.os's Windows file is written against. A wrapper is named
// after the Win32 function it calls, `sys_NAME` for the import NAME; its
// result is the function's own (a BOOL, a HANDLE, a count): Win32 reports
// a failure in as many ways as it has functions (0, -1, NULL,
// INVALID_HANDLE_VALUE, SOCKET_ERROR), so no wrapper gives a
// Result<_, Errno>, and std.os reads GetLastError where the function says
// it failed. A handle crosses as its 64-bit value, a Fd's raw i32
// sign-extended (handles and sockets fit in 32 bits, docs/windows.md §3.1);
// a string as the address of its first UTF-16 unit.

use hal.host.{Errno, Fd, Import, fd_raw}

pub const KERNEL32: Str = "kernel32.dll"
pub const NTDLL: Str = "ntdll.dll"
pub const WS2_32: Str = "ws2_32.dll"
pub const SYNCH: Str = "api-ms-win-core-synch-l1-2-0.dll"
pub const BCRYPT: Str = "bcrypt.dll"

pub const IMPORTS: [Import; 102] = [
    // kernel32.dll: the process, files and the console
    Import { name: "ExitProcess", lib: KERNEL32, symbol: "ExitProcess", args: 1 },
    Import { name: "GetStdHandle", lib: KERNEL32, symbol: "GetStdHandle", args: 1 },
    Import { name: "WriteFile", lib: KERNEL32, symbol: "WriteFile", args: 5 },
    Import { name: "ReadFile", lib: KERNEL32, symbol: "ReadFile", args: 5 },
    Import { name: "CreateFileW", lib: KERNEL32, symbol: "CreateFileW", args: 7 },
    Import { name: "CloseHandle", lib: KERNEL32, symbol: "CloseHandle", args: 1 },
    Import { name: "FlushFileBuffers", lib: KERNEL32, symbol: "FlushFileBuffers", args: 1 },
    Import { name: "GetFileSizeEx", lib: KERNEL32, symbol: "GetFileSizeEx", args: 2 },
    Import { name: "SetFilePointerEx", lib: KERNEL32, symbol: "SetFilePointerEx", args: 4 },
    Import { name: "GetFileType", lib: KERNEL32, symbol: "GetFileType", args: 1 },
    Import { name: "DeleteFileW", lib: KERNEL32, symbol: "DeleteFileW", args: 1 },
    Import { name: "CreateDirectoryW", lib: KERNEL32, symbol: "CreateDirectoryW", args: 2 },
    Import { name: "RemoveDirectoryW", lib: KERNEL32, symbol: "RemoveDirectoryW", args: 1 },
    Import { name: "GetFileAttributesW", lib: KERNEL32, symbol: "GetFileAttributesW", args: 1 },
    Import { name: "FindFirstFileW", lib: KERNEL32, symbol: "FindFirstFileW", args: 2 },
    Import { name: "FindNextFileW", lib: KERNEL32, symbol: "FindNextFileW", args: 2 },
    Import { name: "FindClose", lib: KERNEL32, symbol: "FindClose", args: 1 },
    Import { name: "CreateFileMappingW", lib: KERNEL32, symbol: "CreateFileMappingW", args: 6 },
    Import { name: "MapViewOfFile", lib: KERNEL32, symbol: "MapViewOfFile", args: 5 },
    Import { name: "UnmapViewOfFile", lib: KERNEL32, symbol: "UnmapViewOfFile", args: 1 },
    Import { name: "CreatePipe", lib: KERNEL32, symbol: "CreatePipe", args: 4 },
    Import { name: "SetHandleInformation", lib: KERNEL32, symbol: "SetHandleInformation", args: 3 },
    Import { name: "GetLastError", lib: KERNEL32, symbol: "GetLastError", args: 0 },
    Import { name: "SetLastError", lib: KERNEL32, symbol: "SetLastError", args: 1 },
    // kernel32.dll: memory
    Import { name: "VirtualAlloc", lib: KERNEL32, symbol: "VirtualAlloc", args: 4 },
    Import { name: "VirtualFree", lib: KERNEL32, symbol: "VirtualFree", args: 3 },
    Import { name: "VirtualProtect", lib: KERNEL32, symbol: "VirtualProtect", args: 4 },
    Import { name: "VirtualQuery", lib: KERNEL32, symbol: "VirtualQuery", args: 3 },
    // kernel32.dll: the I/O completion port (the executor's wake source, os.iocp)
    Import { name: "CreateIoCompletionPort", lib: KERNEL32, symbol: "CreateIoCompletionPort", args: 4 },
    Import { name: "GetQueuedCompletionStatusEx", lib: KERNEL32, symbol: "GetQueuedCompletionStatusEx", args: 6 },
    Import { name: "PostQueuedCompletionStatus", lib: KERNEL32, symbol: "PostQueuedCompletionStatus", args: 4 },
    Import { name: "SetFileCompletionNotificationModes", lib: KERNEL32, symbol: "SetFileCompletionNotificationModes", args: 2 },
    // kernel32.dll: threads, processes, the console's control events
    Import { name: "CreateThread", lib: KERNEL32, symbol: "CreateThread", args: 6 },
    Import { name: "WaitForSingleObject", lib: KERNEL32, symbol: "WaitForSingleObject", args: 2 },
    Import { name: "GetCurrentProcess", lib: KERNEL32, symbol: "GetCurrentProcess", args: 0 },
    Import { name: "GetCurrentProcessId", lib: KERNEL32, symbol: "GetCurrentProcessId", args: 0 },
    Import { name: "GetCurrentThreadId", lib: KERNEL32, symbol: "GetCurrentThreadId", args: 0 },
    Import { name: "OpenProcess", lib: KERNEL32, symbol: "OpenProcess", args: 3 },
    Import { name: "TerminateProcess", lib: KERNEL32, symbol: "TerminateProcess", args: 2 },
    Import { name: "GetExitCodeProcess", lib: KERNEL32, symbol: "GetExitCodeProcess", args: 2 },
    Import { name: "CreateProcessW", lib: KERNEL32, symbol: "CreateProcessW", args: 10 },
    Import { name: "GenerateConsoleCtrlEvent", lib: KERNEL32, symbol: "GenerateConsoleCtrlEvent", args: 2 },
    Import { name: "GetProcessTimes", lib: KERNEL32, symbol: "GetProcessTimes", args: 5 },
    Import { name: "K32GetProcessMemoryInfo", lib: KERNEL32, symbol: "K32GetProcessMemoryInfo", args: 3 },
    Import { name: "GetSystemInfo", lib: KERNEL32, symbol: "GetSystemInfo", args: 1 },
    Import { name: "GetActiveProcessorCount", lib: KERNEL32, symbol: "GetActiveProcessorCount", args: 1 },
    // kernel32.dll: clocks and sleep
    Import { name: "QueryPerformanceCounter", lib: KERNEL32, symbol: "QueryPerformanceCounter", args: 1 },
    Import { name: "QueryPerformanceFrequency", lib: KERNEL32, symbol: "QueryPerformanceFrequency", args: 1 },
    Import { name: "GetSystemTimePreciseAsFileTime", lib: KERNEL32, symbol: "GetSystemTimePreciseAsFileTime", args: 1 },
    Import { name: "Sleep", lib: KERNEL32, symbol: "Sleep", args: 1 },
    // kernel32.dll: the command line, the environment, text
    Import { name: "GetCommandLineW", lib: KERNEL32, symbol: "GetCommandLineW", args: 0 },
    Import { name: "GetEnvironmentVariableW", lib: KERNEL32, symbol: "GetEnvironmentVariableW", args: 3 },
    Import { name: "MultiByteToWideChar", lib: KERNEL32, symbol: "MultiByteToWideChar", args: 6 },
    Import { name: "WideCharToMultiByte", lib: KERNEL32, symbol: "WideCharToMultiByte", args: 8 },
    // ntdll.dll: the AFD poll the IOCP wake source arms (docs/windows.md §5.2)
    Import { name: "NtCreateFile", lib: NTDLL, symbol: "NtCreateFile", args: 11 },
    Import { name: "NtDeviceIoControlFile", lib: NTDLL, symbol: "NtDeviceIoControlFile", args: 10 },
    Import { name: "NtCancelIoFileEx", lib: NTDLL, symbol: "NtCancelIoFileEx", args: 3 },
    Import { name: "RtlNtStatusToDosError", lib: NTDLL, symbol: "RtlNtStatusToDosError", args: 1 },
    // ws2_32.dll: Winsock 2
    Import { name: "WSAStartup", lib: WS2_32, symbol: "WSAStartup", args: 2 },
    Import { name: "WSAGetLastError", lib: WS2_32, symbol: "WSAGetLastError", args: 0 },
    Import { name: "WSASocketW", lib: WS2_32, symbol: "WSASocketW", args: 6 },
    Import { name: "WSAPoll", lib: WS2_32, symbol: "WSAPoll", args: 3 },
    Import { name: "bind", lib: WS2_32, symbol: "bind", args: 3 },
    Import { name: "listen", lib: WS2_32, symbol: "listen", args: 2 },
    Import { name: "accept", lib: WS2_32, symbol: "accept", args: 3 },
    Import { name: "connect", lib: WS2_32, symbol: "connect", args: 3 },
    Import { name: "send", lib: WS2_32, symbol: "send", args: 4 },
    Import { name: "recv", lib: WS2_32, symbol: "recv", args: 4 },
    Import { name: "sendto", lib: WS2_32, symbol: "sendto", args: 6 },
    Import { name: "recvfrom", lib: WS2_32, symbol: "recvfrom", args: 6 },
    Import { name: "setsockopt", lib: WS2_32, symbol: "setsockopt", args: 5 },
    Import { name: "getsockopt", lib: WS2_32, symbol: "getsockopt", args: 5 },
    Import { name: "getsockname", lib: WS2_32, symbol: "getsockname", args: 3 },
    Import { name: "shutdown", lib: WS2_32, symbol: "shutdown", args: 2 },
    Import { name: "closesocket", lib: WS2_32, symbol: "closesocket", args: 1 },
    Import { name: "ioctlsocket", lib: WS2_32, symbol: "ioctlsocket", args: 3 },
    // the API set of WaitOnAddress (kernel32 does not export it): std.thread's park
    Import { name: "WaitOnAddress", lib: SYNCH, symbol: "WaitOnAddress", args: 4 },
    Import { name: "WakeByAddressSingle", lib: SYNCH, symbol: "WakeByAddressSingle", args: 1 },
    Import { name: "WakeByAddressAll", lib: SYNCH, symbol: "WakeByAddressAll", args: 1 },
    // bcrypt.dll: the system's random numbers (std.tls's keys)
    Import { name: "BCryptGenRandom", lib: BCRYPT, symbol: "BCryptGenRandom", args: 4 },
    // kernel32.dll: what the runtime itself imports (src/x64_win.c), listed so
    // that the table is the image's whole boundary
    Import { name: "ExitThread", lib: KERNEL32, symbol: "ExitThread", args: 1 },
    Import { name: "SetErrorMode", lib: KERNEL32, symbol: "SetErrorMode", args: 1 },
    Import { name: "AddVectoredExceptionHandler", lib: KERNEL32, symbol: "AddVectoredExceptionHandler", args: 2 },
    Import { name: "SetConsoleCtrlHandler", lib: KERNEL32, symbol: "SetConsoleCtrlHandler", args: 2 },
    Import { name: "SetUnhandledExceptionFilter", lib: KERNEL32, symbol: "SetUnhandledExceptionFilter", args: 1 },
    Import { name: "TlsAlloc", lib: KERNEL32, symbol: "TlsAlloc", args: 0 },
    Import { name: "K32QueryWorkingSetEx", lib: KERNEL32, symbol: "K32QueryWorkingSetEx", args: 3 },
    Import { name: "SetThreadStackGuarantee", lib: KERNEL32, symbol: "SetThreadStackGuarantee", args: 1 },
    Import { name: "AcquireSRWLockExclusive", lib: KERNEL32, symbol: "AcquireSRWLockExclusive", args: 1 },
    Import { name: "ReleaseSRWLockExclusive", lib: KERNEL32, symbol: "ReleaseSRWLockExclusive", args: 1 },
    // a signal from another process: the target's event (docs/windows.md §4.4, §5.5)
    Import { name: "CreateEventW", lib: KERNEL32, symbol: "CreateEventW", args: 4 },
    Import { name: "RegisterWaitForSingleObject", lib: KERNEL32, symbol: "RegisterWaitForSingleObject", args: 6 },
    Import { name: "OpenEventW", lib: KERNEL32, symbol: "OpenEventW", args: 3 },
    Import { name: "SetEvent", lib: KERNEL32, symbol: "SetEvent", args: 1 },
    // mote prof's timer thread (docs/windows.md §4.7)
    Import { name: "DuplicateHandle", lib: KERNEL32, symbol: "DuplicateHandle", args: 7 },
    Import { name: "SetThreadPriority", lib: KERNEL32, symbol: "SetThreadPriority", args: 2 },
    Import { name: "CreateWaitableTimerExW", lib: KERNEL32, symbol: "CreateWaitableTimerExW", args: 4 },
    Import { name: "SetWaitableTimer", lib: KERNEL32, symbol: "SetWaitableTimer", args: 6 },
    Import { name: "QueryThreadCycleTime", lib: KERNEL32, symbol: "QueryThreadCycleTime", args: 2 },
    Import { name: "SuspendThread", lib: KERNEL32, symbol: "SuspendThread", args: 1 },
    Import { name: "ResumeThread", lib: KERNEL32, symbol: "ResumeThread", args: 1 },
    Import { name: "GetThreadContext", lib: KERNEL32, symbol: "GetThreadContext", args: 2 },
]

// ---- kernel32.dll ----------------------------------------------------------

#[intrinsic] pub fn sys_ExitProcess(code: u32) -> never
#[intrinsic] pub fn sys_GetStdHandle(which: i32) -> i64
#[intrinsic] pub fn sys_WriteFile(h: i64, data: &[u8], written: &mut u32, ovl: usize) -> i32
#[intrinsic] pub fn sys_ReadFile(h: i64, buf: &mut [u8], got: &mut u32, ovl: usize) -> i32
#[intrinsic] pub fn sys_CreateFileW(path: &u16, access: u32, share: u32, sa: usize, disposition: u32, flags: u32, template: usize) -> i64
#[intrinsic] pub fn sys_CloseHandle(h: i64) -> i32
#[intrinsic] pub fn sys_FlushFileBuffers(h: i64) -> i32
#[intrinsic] pub fn sys_GetFileSizeEx(h: i64, size: &mut i64) -> i32
#[intrinsic] pub fn sys_SetFilePointerEx(h: i64, dist: i64, new: usize, method: u32) -> i32
#[intrinsic] pub fn sys_GetFileType(h: i64) -> u32
#[intrinsic] pub fn sys_DeleteFileW(path: &u16) -> i32
#[intrinsic] pub fn sys_CreateDirectoryW(path: &u16, sa: usize) -> i32
#[intrinsic] pub fn sys_RemoveDirectoryW(path: &u16) -> i32
#[intrinsic] pub fn sys_GetFileAttributesW(path: &u16) -> u32
#[intrinsic] pub fn sys_FindFirstFileW(pattern: &u16, data: &mut FindData) -> i64
#[intrinsic] pub fn sys_FindNextFileW(h: i64, data: &mut FindData) -> i32
#[intrinsic] pub fn sys_FindClose(h: i64) -> i32
#[intrinsic] pub fn sys_CreateFileMappingW(h: i64, sa: usize, protect: u32, size_hi: u32, size_lo: u32, name: usize) -> i64
#[intrinsic] pub fn sys_MapViewOfFile(map: i64, access: u32, off_hi: u32, off_lo: u32, len: usize) -> usize
#[intrinsic] pub fn sys_UnmapViewOfFile(addr: usize) -> i32
#[intrinsic] pub fn sys_CreatePipe(read: &mut i64, write: &mut i64, sa: usize, size: u32) -> i32
#[intrinsic] pub fn sys_SetHandleInformation(h: i64, mask: u32, flags: u32) -> i32
#[intrinsic] pub fn sys_GetLastError() -> u32
#[intrinsic] pub fn sys_SetLastError(code: u32)
#[intrinsic] pub fn sys_VirtualAlloc(addr: usize, len: usize, kind: u32, protect: u32) -> usize
#[intrinsic] pub fn sys_VirtualFree(addr: usize, len: usize, kind: u32) -> i32
#[intrinsic] pub fn sys_VirtualProtect(addr: usize, len: usize, protect: u32, old: &mut u32) -> i32
#[intrinsic] pub fn sys_CreateIoCompletionPort(h: i64, port: i64, key: usize, threads: u32) -> i64
#[intrinsic] pub fn sys_GetQueuedCompletionStatusEx(port: i64, entries: &mut [OverlappedEntry; 128], count: u32, removed: &mut u32, ms: u32, alertable: i32) -> i32
#[intrinsic] pub fn sys_PostQueuedCompletionStatus(port: i64, bytes: u32, key: usize, ovl: usize) -> i32
#[intrinsic] pub fn sys_SetFileCompletionNotificationModes(h: i64, flags: u8) -> i32
#[intrinsic] pub fn sys_CreateThread(sa: usize, stack: usize, entry: usize, arg: usize, flags: u32, tid: usize) -> i64
#[intrinsic] pub fn sys_WaitForSingleObject(h: i64, ms: u32) -> u32
#[intrinsic] pub fn sys_GetCurrentProcess() -> i64
#[intrinsic] pub fn sys_GetCurrentProcessId() -> u32
#[intrinsic] pub fn sys_GetCurrentThreadId() -> u32
#[intrinsic] pub fn sys_OpenProcess(access: u32, inherit: i32, pid: u32) -> i64
#[intrinsic] pub fn sys_OpenEventW(access: u32, inherit: i32, name: &u16) -> i64
#[intrinsic] pub fn sys_SetEvent(h: i64) -> i32
#[intrinsic] pub fn sys_TerminateProcess(h: i64, code: u32) -> i32
#[intrinsic] pub fn sys_GetExitCodeProcess(h: i64, code: &mut u32) -> i32
#[intrinsic] pub fn sys_CreateProcessW(app: usize, cmdline: &mut u16, psa: usize, tsa: usize, inherit: i32, flags: u32, env: usize, cwd: usize, si: &StartupInfo, pi: &mut ProcessInfo) -> i32
#[intrinsic] pub fn sys_GenerateConsoleCtrlEvent(event: u32, group: u32) -> i32
#[intrinsic] pub fn sys_GetProcessTimes(h: i64, created: &mut u64, exited: &mut u64, kernel: &mut u64, user: &mut u64) -> i32
#[intrinsic] pub fn sys_K32GetProcessMemoryInfo(h: i64, counters: &mut MemoryCounters, size: u32) -> i32
#[intrinsic] pub fn sys_GetSystemInfo(info: &mut SystemInfo)
#[intrinsic] pub fn sys_GetActiveProcessorCount(group: u16) -> u32
#[intrinsic] pub fn sys_QueryPerformanceCounter(count: &mut i64) -> i32
#[intrinsic] pub fn sys_QueryPerformanceFrequency(freq: &mut i64) -> i32
#[intrinsic] pub fn sys_GetSystemTimePreciseAsFileTime(ft: &mut u64)
#[intrinsic] pub fn sys_Sleep(ms: u32)
#[intrinsic] pub fn sys_GetCommandLineW() -> usize
#[intrinsic] pub fn sys_GetEnvironmentVariableW(name: &u16, buf: &mut [u16; 4096], size: u32) -> u32
#[intrinsic] pub fn sys_MultiByteToWideChar(cp: u32, flags: u32, src: usize, srclen: i32, dst: usize, dstlen: i32) -> i32
#[intrinsic] pub fn sys_WideCharToMultiByte(cp: u32, flags: u32, src: usize, srclen: i32, dst: usize, dstlen: i32, dflt: usize, used: usize) -> i32

// ---- ntdll.dll ---------------------------------------------------------------

#[intrinsic] pub fn sys_NtCreateFile(h: &mut i64, access: u32, attrs: &ObjectAttributes, iosb: &mut IoStatus, alloc: usize, file_attrs: u32, share: u32, disposition: u32, options: u32, ea: usize, ealen: u32) -> i32
#[intrinsic] pub fn sys_NtDeviceIoControlFile(h: i64, event: usize, apc: usize, ctx: usize, iosb: usize, code: u32, input: usize, inlen: u32, output: usize, outlen: u32) -> i32
#[intrinsic] pub fn sys_NtCancelIoFileEx(h: i64, iosb: usize, out: &mut IoStatus) -> i32
#[intrinsic] pub fn sys_RtlNtStatusToDosError(status: i32) -> u32

// ---- ws2_32.dll ----------------------------------------------------------------

#[intrinsic] pub fn sys_WSAStartup(version: u16, data: &mut [u8; 512]) -> i32
#[intrinsic] pub fn sys_WSAGetLastError() -> i32
#[intrinsic] pub fn sys_WSASocketW(af: i32, kind: i32, proto: i32, info: usize, group: u32, flags: u32) -> i64
#[intrinsic] pub fn sys_WSAPoll(fds: &mut PollFd, n: u32, ms: i32) -> i32
#[intrinsic] pub fn sys_bind(s: &Fd, addr: &[u8; 16], len: i32) -> i32
#[intrinsic] pub fn sys_listen(s: &Fd, backlog: i32) -> i32
#[intrinsic] pub fn sys_accept(s: &Fd, addr: usize, len: usize) -> i64
#[intrinsic] pub fn sys_connect(s: &Fd, addr: &[u8; 16], len: i32) -> i32
#[intrinsic] pub fn sys_send(s: &Fd, data: &[u8], flags: i32) -> i32
#[intrinsic] pub fn sys_recv(s: &Fd, buf: &mut [u8], flags: i32) -> i32
#[intrinsic] pub fn sys_sendto(s: &Fd, data: &[u8], flags: i32, to: usize, tolen: i32) -> i32
#[intrinsic] pub fn sys_recvfrom(s: &Fd, buf: &mut [u8], flags: i32, peer: usize, peerlen: usize) -> i32
#[intrinsic] pub fn sys_setsockopt(s: &Fd, level: i32, name: i32, value: &i32, len: i32) -> i32
#[intrinsic] pub fn sys_getsockopt(s: &Fd, level: i32, name: i32, value: &mut i32, len: &mut i32) -> i32
#[intrinsic] pub fn sys_getsockname(s: &Fd, addr: &mut [u8; 16], len: &mut i32) -> i32
#[intrinsic] pub fn sys_shutdown(s: &Fd, how: i32) -> i32
#[intrinsic] pub fn sys_closesocket(s: i64) -> i32
#[intrinsic] pub fn sys_ioctlsocket(s: &Fd, cmd: u32, arg: &mut u32) -> i32

// ---- api-ms-win-core-synch-l1-2-0.dll ----------------------------------------------

#[intrinsic] pub fn sys_WaitOnAddress(addr: usize, compare: &u32, size: usize, ms: u32) -> i32
#[intrinsic] pub fn sys_WakeByAddressSingle(addr: usize)
#[intrinsic] pub fn sys_WakeByAddressAll(addr: usize)

// ---- bcrypt.dll ----------------------------------------------------------------------

#[intrinsic] pub fn sys_BCryptGenRandom(alg: usize, buf: &mut [u8], flags: u32) -> i32

// ---- the structures they take ---------------------------------------------------

// WIN32_FIND_DATAW: attributes, three FILETIMEs, the size, two reserved
// words, the name (260 units) and the 8.3 name (14 units): 592 bytes.
pub struct FindData c {
    pub attrs: u32,
    pub times: [u32; 6],
    pub size_hi: u32,
    pub size_lo: u32,
    pub reserved: [u32; 2],
    pub name: [u16; 260],
    pub alt: [u16; 14],
}

// OVERLAPPED_ENTRY: the completion key, the OVERLAPPED pointer (for an
// AFD poll: the context it was issued with), Internal, the bytes.
pub struct OverlappedEntry c {
    pub key: usize,
    pub ovl: usize,
    pub internal: usize,
    pub bytes: u32,
}

// IO_STATUS_BLOCK: the NTSTATUS (in a pointer-sized union) and Information.
pub struct IoStatus c {
    pub status: i64,
    pub info: usize,
}

// UNICODE_STRING and OBJECT_ATTRIBUTES (\Device\Afd's name for NtCreateFile).
pub struct UnicodeString c {
    pub len: u16,
    pub max: u16,
    pub buf: usize,
}

pub struct ObjectAttributes c {
    pub len: u32,
    pub root: usize,
    pub name: usize,
    pub attrs: u32,
    pub sd: usize,
    pub qos: usize,
}

// WSAPOLLFD: the socket, the events asked for, those that came.
pub struct PollFd c {
    pub fd: i64,
    pub events: i16,
    pub revents: i16,
}

// STARTUPINFOW (104 bytes) with the standard handles at 80, 88, 96, and
// PROCESS_INFORMATION.
pub struct StartupInfo c {
    pub cb: u32,
    pub reserved: usize,
    pub desktop: usize,
    pub title: usize,
    pub x: u32,
    pub y: u32,
    pub xsize: u32,
    pub ysize: u32,
    pub xchars: u32,
    pub ychars: u32,
    pub fill: u32,
    pub flags: u32,
    pub show: u16,
    pub reserved2: u16,
    pub reserved3: usize,
    pub stdin: i64,
    pub stdout: i64,
    pub stderr: i64,
}

pub struct ProcessInfo c {
    pub process: i64,
    pub thread: i64,
    pub pid: u32,
    pub tid: u32,
}

// PROCESS_MEMORY_COUNTERS (72 bytes): the working set and its peak.
pub struct MemoryCounters c {
    pub cb: u32,
    pub faults: u32,
    pub peak_ws: usize,
    pub ws: usize,
    pub quota: [usize; 4],
    pub pagefile: usize,
    pub peak_pagefile: usize,
}

// SYSTEM_INFO (48 bytes): the page size and the processors.
pub struct SystemInfo c {
    pub arch: u16,
    pub reserved: u16,
    pub page_size: u32,
    pub min_addr: usize,
    pub max_addr: usize,
    pub mask: usize,
    pub cpus: u32,
    pub kind: u32,
    pub granularity: u32,
    pub level: u16,
    pub revision: u16,
}

// OVERLAPPED: Internal, InternalHigh, the offset's two halves, hEvent. A
// synchronous handle's ReadFile and WriteFile at an offset (os.sys's pread).
pub struct Overlapped c {
    pub internal: usize,
    pub internal_high: usize,
    pub offset: u32,
    pub offset_high: u32,
    pub event: usize,
}

// ---- the errors ---------------------------------------------------------------------

// A Win32 or Winsock error as os.sys's errno (docs/windows.md §5.1): the
// POSIX error it means, by Linux's numbers, so that a program compares
// with sys.ENOENT on every host and a test's lines are the same on all
// of them; one with no POSIX name keeps its code, plus 0x10000.
// The table: each Win32 or Winsock code and the errno it means (both fit u16),
// searched in order (a table, not a match: a hello that writes is 1.5 KB
// smaller for it).
const ERRNOS: [u16; 92] = [
    2, 2,           // ERROR_FILE_NOT_FOUND: ENOENT
    3, 2,           // ERROR_PATH_NOT_FOUND
    4, 24,          // ERROR_TOO_MANY_OPEN_FILES: EMFILE
    5, 13,          // ERROR_ACCESS_DENIED: EACCES
    6, 9,           // ERROR_INVALID_HANDLE: EBADF
    8, 12,          // ERROR_NOT_ENOUGH_MEMORY: ENOMEM
    14, 12,         // ERROR_OUTOFMEMORY
    15, 2,          // ERROR_INVALID_DRIVE
    18, 2,          // ERROR_NO_MORE_FILES
    32, 16,         // ERROR_SHARING_VIOLATION: EBUSY
    33, 16,         // ERROR_LOCK_VIOLATION
    80, 17,         // ERROR_FILE_EXISTS: EEXIST
    87, 22,         // ERROR_INVALID_PARAMETER: EINVAL
    109, 32,        // ERROR_BROKEN_PIPE: EPIPE
    112, 28,        // ERROR_DISK_FULL: ENOSPC
    123, 2,         // ERROR_INVALID_NAME
    145, 39,        // ERROR_DIR_NOT_EMPTY: ENOTEMPTY
    183, 17,        // ERROR_ALREADY_EXISTS
    206, 36,        // ERROR_FILENAME_EXCED_RANGE: ENAMETOOLONG
    232, 32,        // ERROR_NO_DATA
    267, 20,        // ERROR_DIRECTORY: ENOTDIR
    995, 125,       // ERROR_OPERATION_ABORTED: ECANCELED
    10004, 4,       // WSAEINTR: EINTR
    10009, 9,       // WSAEBADF
    10013, 13,      // WSAEACCES
    10014, 14,      // WSAEFAULT: EFAULT
    10022, 22,      // WSAEINVAL
    10024, 24,      // WSAEMFILE
    10035, 11,      // WSAEWOULDBLOCK: EAGAIN
    10036, 115,     // WSAEINPROGRESS: EINPROGRESS
    10037, 114,     // WSAEALREADY: EALREADY
    10038, 88,      // WSAENOTSOCK: ENOTSOCK
    10040, 90,      // WSAEMSGSIZE: EMSGSIZE
    10048, 98,      // WSAEADDRINUSE: EADDRINUSE
    10049, 99,      // WSAEADDRNOTAVAIL: EADDRNOTAVAIL
    10050, 100,     // WSAENETDOWN: ENETDOWN
    10051, 101,     // WSAENETUNREACH: ENETUNREACH
    10053, 103,     // WSAECONNABORTED: ECONNABORTED
    10054, 104,     // WSAECONNRESET: ECONNRESET
    10055, 105,     // WSAENOBUFS: ENOBUFS
    10056, 106,     // WSAEISCONN: EISCONN
    10057, 107,     // WSAENOTCONN: ENOTCONN
    10058, 32,      // WSAESHUTDOWN: EPIPE
    10060, 110,     // WSAETIMEDOUT: ETIMEDOUT
    10061, 111,     // WSAECONNREFUSED: ECONNREFUSED
    10065, 113,     // WSAEHOSTUNREACH: EHOSTUNREACH
]

pub fn errno_of(code: u32) -> Errno {
    if code == 0 {
        return Errno { code: 0 }
    }
    var i: usize = 0
    while i + 1 < 92 {
        if ERRNOS[i] as u32 == code {
            return Errno { code: ERRNOS[i + 1] as i32 }
        }
        i += 2
    }
    Errno { code: (code + 0x10000) as i32 }
}

// The calling thread's last error, as errno_of makes it.
pub fn last_errno() -> Errno { errno_of(sys_GetLastError()) }

// ---- the names every host's std.os file reads -------------------------------------

// The standard streams as the raw descriptors 0, 1 and 2 (hal.host's
// STDIN_RAW, STDOUT_RAW, STDERR_RAW): a real handle is a multiple of 4 and
// never one of them (docs/windows.md §3.1), so these stand for
// GetStdHandle's.
pub fn handle_of(fd: &Fd) -> i64 {
    let raw = fd_raw(fd)
    if raw >= 0 && raw <= 2 { sys_GetStdHandle(-10 - raw) } else { raw as i64 }
}

// read(2) and write(2) on a handle (os.stdio and os.wake call them by
// these names on every host): the bytes, or the error.
pub fn sys_read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> {
    var got: u32 = 0
    if sys_ReadFile(handle_of(fd), buf, &mut got, 0) == 0 {
        let e = sys_GetLastError()
        // a pipe whose writer has gone reads as its end, as read(2) gives 0
        if e == 109 {
            return Ok(0)
        }
        return Err(errno_of(e))
    }
    Ok(got as usize)
}

pub fn sys_write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> {
    var put: u32 = 0
    if sys_WriteFile(handle_of(fd), data, &mut put, 0) == 0 {
        return Err(last_errno())
    }
    Ok(put as usize)
}
