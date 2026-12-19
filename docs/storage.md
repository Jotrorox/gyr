# Encrypted local storage

Use `std.os.vault` for files whose key lives in the current user's credential
store. Use `std.os.storage` if the application already has a random 32-byte
key. Both write the same record format. Applications that only need to
store a small secret can use `std.os.keychain` directly.

## Saving and loading a file

Provision a dedicated key once when setting up a new vault. The application
must serialize setup for a given service and account. Checking for an entry
and creating it are separate operations on the native stores. An existing
entry yields `vault.Error.Exists`. Never provision a replacement because a
read failed. A lost key makes existing records unreadable.

```gyr
use std.os.vault

fn setup() -> Result<(), vault.Error> {
    vault.provision("org.example.editor", "local-storage-v1")
}

fn save_preferences(path: &[u8], data: &[u8]) -> Result<(), vault.Error> {
    var work: [u8; 4148] = [0; 4148]
    vault.save("org.example.editor", "local-storage-v1", path, "preferences", data, &mut work)
}

fn load_preferences(path: &[u8], work: &mut [u8]) -> Result<usize, vault.Error> {
    vault.load("org.example.editor", "local-storage-v1", path, "preferences", work)
}
```

The example allows 4096 bytes of plaintext plus 52 bytes of overhead. On
success, read `work[0..n]` where `n` is the returned length. Discard the
workspace on error. Keep paths, keys and context separate from the workspace.
The context is authenticated and supplied by the application on every read.
Choose a distinct stable identifier for each logical record under one key.
This prevents swapping two records with different identifiers. Replaying a
previously valid record for the same identifier still succeeds. Applications
needing rollback protection must keep a trusted version elsewhere.

Save encrypts the record before writing a sibling file, syncing it and
renaming it over the destination. On POSIX the replacement mode is 0600.
Windows files inherit directory permissions. Use an application-owned private
directory on all platforms. Concurrent writes replace the whole file, with
the last successful rename winning. File names, lengths and timestamps remain
visible. These APIs do not promise erasure of compiler-generated copies,
process memory, old files, backups or swap.

## Native credentials

`keychain.store(service, account, secret)` creates or replaces one entry.
`keychain.load(service, account, out)` returns the number of bytes copied.
It leaves the buffer untouched on failure, including `TooSmall`.
`keychain.delete(service, account)` removes one entry. Errors are
`Invalid`, `NotFound`, `TooSmall`, `Denied` and `Unavailable`. Some
providers report a denied or unavailable request as a generic failure.

Service and account names are public, case-sensitive byte strings of 1–128
bytes each, excluding NUL. The target is `gyr/<hex service>/<hex account>`.
Secrets are 1–2560 arbitrary bytes, including embedded zeros. Calls are
synchronous and may prompt or block. Keep them off the UI thread.

| Gyr host | Credential backend |
|---|---|
| macos-aarch64 | [Security.framework](https://developer.apple.com/documentation/security/keychain-services) generic passwords under service `org.gyr.Keychain` |
| linux-aarch64, linux-x86_64 | [libsecret 0.19+](https://gnome.pages.gitlab.gnome.org/libsecret/func.password_store_binary_sync.html), GLib and a session Secret Service provider |
| windows-x86_64 | [Windows Credential Manager](https://learn.microsoft.com/en-us/windows/win32/api/wincred/ns-wincred-credentialw) generic credentials for the current user on this machine |

Linux programs using these calls dynamically link `libsecret-1.so.0` and
`libglib-2.0.so.0`. Install both before starting the program. Without an
available service, operations can fail. There is no plaintext fallback.
Access is governed by the OS account and provider policy. Keep keys out of
command lines, logs, source control and files beside the ciphertext.

## Explicit keys and record format

`crypto.storage.generate_key()` uses the operating system's random generator.
Supply this key to `os.storage.save(path, &key, context, plaintext, &mut work)`
and `os.storage.load(path, &key, context, &mut work)`. The file functions
report `Io(errno)` or `Crypto(error)`. They do not require a keychain or TLS
feature. The caller must persist the key separately. A password is unsuitable
as a raw key.

For byte buffers use `crypto.storage.seal(&key, context, plaintext, &mut out)`
and `crypto.storage.open_in_place(&key, context, &mut out[0..written])`.
Opening checks the tag before decryption. On success it moves plaintext to
the front and clears the remainder of the record. On failure it leaves the
record unchanged. Errors are `NoSpace`, `TooLarge`, `Random` and `Invalid`.
The last covers malformed data, wrong keys, wrong context and invalid tags.

| Byte range | Version 1 record |
|---|---|
| 0–3 | `47 59 52 01` in hex |
| 4–35 | Fresh 32-byte OS random salt |
| 36 through the byte before the tag | Ciphertext, same size as the plaintext |
| Last 16 bytes | Poly1305 tag |

[HKDF-SHA256](https://www.rfc-editor.org/rfc/rfc5869.html) takes the salt,
master key as input key material and the four version bytes as info.
The first 32 output bytes form the record key and the next 12 form the nonce
for [ChaCha20-Poly1305](https://www.rfc-editor.org/rfc/rfc8439.html).
The additional authenticated data is exactly the caller's context.

## Tests

`./test/run.sh storage keychain` runs format, interoperability, tamper,
atomic replacement and input checks, and builds the keychain test for
all four hosts. Set `GYR_TEST_KEYCHAIN=1` to exercise the current user's
store. The live test uses a new random account, saves and reloads a file,
checks binary replacement, deletes the test entry and verifies its absence.
