#!/bin/sh
# Makes test/crypto/pss.txt, the RSASSA-PSS vectors test_rsa runs, from the
# files of their publishers. Not in the suite (it needs the downloads);
# the table it makes is committed.
#
#   SigGenPSS_186-3.txt, SigVerPSS_186-3.rsp
#       NIST CAVP, "FIPS 186-4 RSA test vectors", 186-3rsatestvectors.zip:
#       https://csrc.nist.gov/CSRC/media/Projects/Cryptographic-Algorithm-Validation-Program/documents/dss/186-3rsatestvectors.zip
#   rsa_pss_3072_sha256_mgf1_32_test.json
#       Project Wycheproof (C2SP), testvectors_v1:
#       https://raw.githubusercontent.com/C2SP/wycheproof/main/testvectors_v1/rsa_pss_3072_sha256_mgf1_32_test.json
#
# Only the SHA-256 cases of the 2048- and 3072-bit moduli are taken. The
# salt lengths are those the files' headers state: SigGen 20 bytes at
# 2048 bits and 32 at 3072; SigVer 32 at 2048 and 0 at 3072; Wycheproof 32.
#
# usage: test/crypto/extract.sh SigGenPSS_186-3.txt SigVerPSS_186-3.rsp WYCHEPROOF.json >test/crypto/pss.txt

set -eu
export LC_ALL=C
[ $# -eq 3 ] || { echo "usage: extract.sh SIGGEN SIGVER WYCHEPROOF" >&2; exit 2; }

cat <<'HEAD'
# RSASSA-PSS vectors with SHA-256 and MGF1-SHA-256, made by
# test/crypto/extract.sh (which names the sources) and run by
# test/unit/test_rsa.c. Numbers are hexadecimal, big-endian; "-" is the
# empty string.
#
#   key NAME           a key follows: n, e and, for signing, d
#   gen MSG SALT SIG   signing MSG with this salt gives exactly SIG
#   ver SLEN MSG SIG R verifying SIG over MSG for a salt of SLEN bytes
#                      (decimal) gives R: P (valid) or F (not)
HEAD

tr -d '\r' <"$1" | awk '
	/^\[mod = / { mod = $3 + 0; fresh = 1; next }
	/^n = / { n = $3 }
	/^e = / { e = $3 }
	/^d = / { d = $3 }
	/^SHAAlg = / { sha = $3 }
	/^Msg = / { msg = $3 }
	/^S = / { s = $3 }
	/^SaltVal = / && sha == "SHA256" && (mod == 2048 || mod == 3072) {
		if (fresh) {
			printf "\n# NIST CAVP SigGenPSS_186-3.txt, [mod = %d], SHA256\n", mod
			printf "key nist-siggen-%d\nn %s\ne %s\nd %s\n", mod, n, e, d
			fresh = 0
		}
		printf "gen %s %s %s\n", msg, $3, s
	}'

tr -d '\r' <"$2" | awk '
	function slen(m) { return m == 2048 ? 32 : 0 }
	/^\[mod = / { mod = $3 + 0; next }
	/^n = / { n = $3; nkey++ }
	/^e = / { e = $3 }
	/^SHAAlg = / { sha = $3 }
	/^Msg = / { msg = $3 }
	/^S = / { s = $3 }
	/^Result = / && sha == "SHA256" && (mod == 2048 || mod == 3072) {
		if (n e != last) {
			printf "\n# NIST CAVP SigVerPSS_186-3.rsp, [mod = %d], SHA256, salt len %d\n", \
				mod, slen(mod)
			printf "key nist-sigver-%d-%d\nn %s\ne %s\n", mod, ++seq, n, e
			last = n e
		}
		why = $0
		sub(/^Result = . */, "", why)
		if (why != "")
			why = "   # " why
		printf "ver %d %s %s %s%s\n", slen(mod), msg, s, $3, why
	}'

tr -d '\r' <"$3" | awk '
	function str(line) {
		sub(/^[^:]*: *"/, "", line)
		sub(/",? *$/, "", line)
		return line
	}
	/"modulus"/ { n = str($0) }
	/"publicExponent"/ {
		printf "\n# Wycheproof rsa_pss_3072_sha256_mgf1_32_test.json\n"
		printf "key wycheproof-3072\nn %s\ne %s\n", n, str($0)
	}
	/"tcId"/ { id = $0; gsub(/[^0-9]/, "", id) }
	/"comment"/ { comment = str($0) }
	/"msg"/ { msg = str($0) }
	/"sig"/ { sig = str($0) }
	/"result"/ {
		r = str($0)
		if (msg == "")
			msg = "-"
		if (sig == "")
			sig = "-"
		printf "ver 32 %s %s %s   # tcId %d: %s\n", msg, sig, (r == "valid" ? "P" : "F"), id, comment
	}'
