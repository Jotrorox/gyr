// os.file: files (docs/os.md §4). A File owns its descriptor, an affine
// hal.host.Fd, so it is closed at most once: closing it twice, or using
// it after close, is a compile-time error. close is its closer
// (docs/async.md §7): a cancelled task's glue calls it. Reads and writes
// block the thread: a regular file is always ready, so kqueue and epoll
// have nothing to wait for. read_async and write_async do not hold the
// executor where the wake source can submit them: on io_uring each is
// one IORING_OP_READ or IORING_OP_WRITE, the task parked until it
// completes (docs/os.md §3.4); elsewhere they are read_at and a write at
// an offset on the spot.

use exec.event
use hal.host
use hal.host.{Errno, Fd, fd_raw}
use os.sys
use os.wake

// rw-r--r--: create's mode, before the process's umask.
pub const MODE: u32 = 0x1A4

pub affine struct File {
    fd: Fd,
}

// The file at path, for reading.
pub fn open(path: &[u8]) -> Result<File, Errno> { open_with(path, sys.O_RDONLY, 0) }

// The file at path, created, or emptied when it was there, for writing.
pub fn create(path: &[u8]) -> Result<File, Errno> {
    open_with(path, sys.O_WRONLY | sys.O_CREAT | sys.O_TRUNC, MODE)
}

// The file at path, created when it was not there, for writing at its end.
pub fn append(path: &[u8]) -> Result<File, Errno> {
    open_with(path, sys.O_WRONLY | sys.O_CREAT | sys.O_APPEND, MODE)
}

// The file at path with open(2)'s flags (os.sys's O_*) and the mode a file
// it creates gets. The descriptor is close-on-exec.
pub fn open_with(path: &[u8], flags: i32, mode: u32) -> Result<File, Errno> {
    let p = sys.cpath(path)?
    let fd = sys.open(sys.first(&p), flags, mode)?
    Ok(File { fd: fd })
}

// Reads at most buf.len() bytes at the file's position: Ok(0) at its end.
pub fn read(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno> {
    loop {
        match sys.read(&f.fd, buf) {
            Ok(n) => return Ok(n),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// Reads at most buf.len() bytes at offset, leaving the position alone.
pub fn read_at(f: &File, buf: &mut [u8], offset: u64) -> Result<usize, Errno> {
    loop {
        match sys.pread(&f.fd, buf, offset) {
            Ok(n) => return Ok(n),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// read_at as an await: on io_uring one submitted read at offset, the
// executor's other tasks running meanwhile.
pub async fn read_async(f: &File, buf: &mut [u8], offset: u64) -> Result<usize, Errno> {
    if host.wake_ring() {
        if event.executor() {
            if buf.len() > 0 {
                return await wake.read(&f.fd, buf, offset)
            }
        }
    }
    read_at(f, buf, offset)
}

// Writes all of data at offset, leaving the position alone; on io_uring
// one submitted write a round (a short one goes on from where it ended).
pub async fn write_async(f: &File, data: &[u8], offset: u64) -> Result<(), Errno> {
    var at: usize = 0
    while at < data.len() {
        var n: usize = 0
        if host.wake_ring() {
            if event.executor() {
                n = await wake.write(&f.fd, &data[at..data.len()], offset + at as u64)?
            } else {
                n = pwrite(f, &data[at..data.len()], offset + at as u64)?
            }
        } else {
            n = pwrite(f, &data[at..data.len()], offset + at as u64)?
        }
        at += n
    }
    Ok(())
}

fn pwrite(f: &File, data: &[u8], offset: u64) -> Result<usize, Errno> {
    loop {
        match sys.pwrite(&f.fd, data, offset) {
            Ok(n) => return Ok(n),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// Reads until buf is full or the file ends: the bytes read.
pub fn read_all(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno> {
    var at: usize = 0
    while at < buf.len() {
        let n = read(f, &mut buf[at..buf.len()])?
        if n == 0 {
            break
        }
        at += n
    }
    Ok(at)
}

// Writes all of data at the file's position.
pub fn write(f: &mut File, data: &[u8]) -> Result<(), Errno> {
    var at: usize = 0
    while at < data.len() {
        match sys.write(&f.fd, &data[at..data.len()]) {
            Ok(n) => { at += n }
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
    Ok(())
}

// What was written reaches the disk.
pub fn sync(f: &File) -> Result<(), Errno> { sys.fsync(&f.fd) }

// The file's size in bytes (fstat).
pub fn size(f: &File) -> Result<u64, Errno> { sys.file_size(&f.fd) }

// The descriptor, borrowed (os.mmap maps it).
pub fn fd(f: &File) -> &Fd { &f.fd }

// The descriptor's number, for the OS (os.process gives it to a child).
pub fn raw(f: &File) -> i32 { fd_raw(&f.fd) }

// A File of a descriptor the program owns (os.process's pipe ends).
pub fn of_fd(fd: Fd) -> File { File { fd: fd } }

// Closes the file. Its closer.
pub fn close(f: File) -> Result<(), Errno> {
    let File { fd } = f
    sys.close(fd)
}

// Removes the name path.
pub fn remove(path: &[u8]) -> Result<(), Errno> {
    let p = sys.cpath(path)?
    sys.unlink(sys.first(&p))
}
