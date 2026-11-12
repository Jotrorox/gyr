# `mote ir` of a program with its constants taken out (docs/drivers.md
# §9.5): what the RP2040's and the RP2350's builds of one program should
# share. Each line of a function is printed after its name and a tab, its
# values renumbered from 1 in the order they appear, its blocks as "bb",
# every number as N, each register's address dropped and the part's name
# as PART; the lines outside functions are left out.
#
#   awk -f ir.awk IR.txt
/^(task|state|static|vector) / { cur = ""; next }
/^fn / { cur = substr($0, 4); sub(/\(.*/, "", cur); sub(/^hal\.devices\.rp2[0-9]+\./, "hal.devices.PART.", cur); n = 0; delete id }
cur == "" { next }
/^}/ { cur = ""; next }
{
	line = $0
	out = ""
	while (match(line, /%[0-9]+/)) {
		v = substr(line, RSTART, RLENGTH)
		if (!(v in id)) id[v] = "%" (++n)
		out = out substr(line, 1, RSTART - 1) id[v]
		line = substr(line, RSTART + RLENGTH)
	}
	line = out line
	gsub(/@0x[0-9a-f]+/, "", line)
	gsub(/rp2040|rp2350/, "PART", line)
	gsub(/bb[0-9]+/, "bb", line)
	out = ""
	while (match(line, /(^|[^A-Za-z_0-9%])(0x[0-9a-f]+|[0-9]+)/)) {
		if (substr(line, RSTART, 1) ~ /[0-9]/) out = out substr(line, 1, RSTART - 1) "N"
		else out = out substr(line, 1, RSTART) "N"
		line = substr(line, RSTART + RLENGTH)
	}
	print cur "\t" out line
}
