#!/bin/sh
# Makes test/tls/vectors/{ecdsa_p256,ed25519,x25519}.txt, the Wycheproof
# tables test/tls/vectors/*.gyr read at compile time, from Project
# Wycheproof's files. Not in the suite (it needs the downloads); the tables
# it makes are committed.
#
#   https://raw.githubusercontent.com/C2SP/wycheproof/main/testvectors_v1/ecdsa_secp256r1_sha256_test.json
#   https://raw.githubusercontent.com/C2SP/wycheproof/main/testvectors_v1/ed25519_test.json
#   https://raw.githubusercontent.com/C2SP/wycheproof/main/testvectors_v1/x25519_test.json
#
# usage: test/tls/vectors/extract.sh ECDSA.json ED25519.json X25519.json DIR
#
# Each line of a table is one test: its verdict (1 valid, 0 invalid, 2
# acceptable: either answer is right), then hexadecimal fields, "-" for
# an empty one. ecdsa_p256.txt: the uncompressed public key, the message,
# the DER signature; ed25519.txt: the public key, the message, the
# signature; x25519.txt: the private key, the public key, the shared
# secret. Signatures longer than 160 bytes are left out (they are all
# invalid DER that a reader refuses at their first length).

set -eu
export LC_ALL=C
[ $# -eq 4 ] || { echo "usage: extract.sh ECDSA ED25519 X25519 DIR" >&2; exit 2; }

python3 -I - "$1" "$2" "$3" "$4" <<'PY'
import json, sys
ec, ed, x, out = sys.argv[1:5]
V = {"valid": "1", "invalid": "0", "acceptable": "2"}
def h(s):
    return s if s else "-"
def write(path, head, rows):
    with open(path, "w") as f:
        f.write(head)
        for r in rows:
            f.write(" ".join(r) + "\n")
d = json.load(open(ec))
rows = []
for g in d["testGroups"]:
    pk = g["publicKey"]["uncompressed"]
    for t in g["tests"]:
        if len(t["sig"]) > 320:
            continue
        rows.append([V[t["result"]], pk, h(t["msg"]), h(t["sig"])])
write(out + "/ecdsa_p256.txt", "# Wycheproof ecdsa_secp256r1_sha256_test.json (%s): verdict key msg sig\n" % d["testGroups"][0]["source"]["version"], rows)
d = json.load(open(ed))
rows = []
for g in d["testGroups"]:
    pk = g["publicKey"]["pk"]
    for t in g["tests"]:
        rows.append([V[t["result"]], pk, h(t["msg"]), h(t["sig"])])
write(out + "/ed25519.txt", "# Wycheproof ed25519_test.json (%s): verdict key msg sig\n" % d["testGroups"][0]["source"]["version"], rows)
d = json.load(open(x))
rows = []
for g in d["testGroups"]:
    for t in g["tests"]:
        rows.append([V[t["result"]], t["private"], t["public"], t["shared"]])
write(out + "/x25519.txt", "# Wycheproof x25519_test.json (%s): verdict private public shared\n" % d["testGroups"][0]["source"]["version"], rows)
PY
