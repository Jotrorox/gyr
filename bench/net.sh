#!/bin/sh
# ESP32-C3 feature matrix. Compare before inlining (including paths which
# later disappear into net.run) and after final static allocation.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
gyr=${GYR:-$root/build/gyr}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-net-size.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$root/bench/net"

# Each token is a function in the post-fold graph or a final static.
check() {
	want=$1
	shift
	for symbol do
		got=no
		if grep -Fxq "$symbol" "$tmp/symbols"; then got=yes; fi
		if [ "$got" != "$want" ]; then
			echo "$name: expected $symbol present=$want, got $got" >&2
			exit 1
		fi
	done
}

echo '# program flash static_ram stack net_ram' >"$tmp/table"
for name in tcp static_tcp tcp_dhcp udp send receive observe dhcp dns combined; do
	"$gyr" size --std "$root/std" "$name.gyr" >"$tmp/size"
	"$gyr" ir --after mconst --std "$root/std" "$name.gyr" >"$tmp/ir"
	awk '$1 == "fn" && $2 ~ /^net[.]/ {sub(/[(<\[].*/, "", $2); print $2}' "$tmp/ir" >"$tmp/symbols"
	awk '$3 ~ /^@net[.]/ {print $3}' "$tmp/size" >>"$tmp/symbols"
	if [ "$name" = observe ]; then
		check yes @net.STATS net.tcp_input net.tcp_refuse
	else
		check no @net.STATS
	fi
	if [ "$name" = receive ]; then
		check no @net.CLOCK_MS @net.CLOCK_TICKS @net.CLOCK_REST @net.KICK net.clock net.drain
	else
		check yes @net.CLOCK_MS net.clock
	fi
	case $name in
	tcp|static_tcp|tcp_dhcp|combined)
		check yes @net.mem.TCBS net.tcp_input net.tcp_poll net.tcp_output_any
		if [ "$name" = tcp ]; then
			check yes net.tcp_syn_sent
			check no @net.LISTEN net.tcp_passive @net.mem.RXB @net.mem.TXB
		else
			check yes net.tcp_passive @net.LISTEN @net.mem.RXB @net.mem.TXB
			check no net.tcp_syn_sent
		fi ;;
	*)
		check no @net.mem.TCBS @net.mem.RXB @net.mem.TXB @net.LISTEN @net.TURN net.tcp_poll net.tcp_output_any net.tcp_segment
		if [ "$name" != observe ]; then check no net.tcp_input; fi ;;
	esac
	case $name in
	dhcp|tcp_dhcp|combined) check yes @net.DHCP net.dhcp_poll net.dhcp_input net.dhcp_output net.udp_begin net.udp_end ;;
	*) check no @net.DHCP net.dhcp_poll net.dhcp_input net.dhcp_output ;;
	esac
	case $name in
	tcp|static_tcp|send) check no net.udp_input ;;
	*) check yes net.udp_input ;;
	esac
	case $name in
	udp|dns|combined) check yes @net.SOCKS @net.UQ @net.UTX net.enqueue net.udp_output net.udp_poll ;;
	send)
		check yes @net.SOCKS @net.UTX net.udp_output net.udp_poll
		check no @net.UQ net.enqueue ;;
	receive|observe)
		check yes @net.SOCKS @net.UQ net.enqueue net.arp_input
		check no @net.UTX @net.ARP net.arp_poll net.arp_output net.udp_output net.udp_poll ;;
	*) check no @net.SOCKS @net.UQ @net.UTX @net.UTX_AT @net.UTXW net.enqueue net.udp_output net.udp_poll ;;
	esac
	case $name in
	dns|combined)
		check yes @net.DNS net.dns.answers_for
		if grep -q 'payload .*V6[.]' "$tmp/ir"; then
			echo "$name: unexpected AAAA decoding in an A-only resolver" >&2
			exit 1
		fi ;;
	*) check no @net.DNS net.dns.answers_for ;;
	esac
	awk -v name="$name" '$1=="flash" {f=$2; r=$7; s=$14} $1=="net" {print name,f,r,s,$3}' "$tmp/size" >>"$tmp/table"
done
cat "$tmp/table"
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp/table" sizes.txt
else
	diff -u sizes.txt "$tmp/table"
fi
