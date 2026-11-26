// mote: check --host macos-aarch64
// Writes a credentials file for std.tls (docs/tls.md §3): a private key's
// DER (PKCS#8, or SEC 1 for P-256) and the certificates of its chain, the
// server's own first, made into tls.Credentials, whose bytes go to OUT.
// The file is what a server loads with bytes.from_bytes<tls.Credentials>.
//
//     mote run --host macos-aarch64 mkcred.mt -- KEY.der OUT.bin CERT.der…
use os.env
use os.file
use os.stdio
use tls

fn read_into(path: &[u8], buf: &mut [u8]) -> Option<usize> {
    var f = match file.open(path) {
        Ok(f) => f,
        Err(_) => return None,
    }
    let r = file.read_all(&mut f, buf)
    let _ = file.close(f)
    match r {
        Ok(n) => if n == buf.len() { None } else { Some(n) },
        Err(_) => None,
    }
}

fn main() -> u8 {
    if env.count() < 4 {
        stdio.err("usage: mkcred KEY.der OUT.bin CERT.der...\n")
        return 2
    }
    var path: [u8; 512] = [0; 512]
    var key: [u8; 512] = [0; 512]
    let pl = env.arg(1, &mut path).unwrap()
    let kn = match read_into(&path[0..pl], &mut key) {
        Some(n) => n,
        None => {
            stdio.err("mkcred: cannot read the key\n")
            return 1
        }
    }
    var chain: [u8; tls.CHAIN_MAX] = [0; tls.CHAIN_MAX]
    var cn: usize = 0
    var i: usize = 3
    while i < env.count() {
        let l = env.arg(i, &mut path).unwrap()
        match read_into(&path[0..l], &mut chain[cn..tls.CHAIN_MAX]) {
            Some(n) => { cn += n }
            None => {
                stdio.err("mkcred: cannot read a certificate, or the chain is above CHAIN_MAX\n")
                return 1
            }
        }
        i += 1
    }
    let cred = match tls.credentials(&key[0..kn], &chain[0..cn]) {
        Some(c) => c,
        None => {
            stdio.err("mkcred: the key is not a P-256 or Ed25519 private key's DER\n")
            return 1
        }
    }
    let ol = env.arg(2, &mut path).unwrap()
    var out = match file.create(&path[0..ol]) {
        Ok(f) => f,
        Err(_) => {
            stdio.err("mkcred: cannot create the output\n")
            return 1
        }
    }
    let ok = file.write(&mut out, &cred.to_bytes()).is_ok()
    let _ = file.close(out)
    if ok { 0 } else { 1 }
}
