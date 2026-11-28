// mote: ir --verify --host windows-x86_64
// A Win64 import of more than eight words (docs/windows.md §1, §2):
// NtDeviceIoControlFile takes ten, the AFD poll's call (os.iocp). The
// verifier took at most eight, the AArch64 and System V hosts' registers,
// and refused os.iocp's NtCreateFile (eleven) after stage mono in every
// verified Windows build until the limit became twelve.
fn main() -> u8 {
    let st = sys_NtDeviceIoControlFile(0, 0, 0, 0, 0, 0x12024, 0, 32, 0, 32)
    st as u8
}
