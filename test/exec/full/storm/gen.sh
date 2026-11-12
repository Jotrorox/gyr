#!/bin/sh
# Writes storm.run.sim's storm: 400 falling edges of GPIO3 from 5 ms, the
# spacing from an LCG (seed 12345): 9 to 136 µs, but 4 µs within every
# second block of 50 edges' first 24 (a burst the consumer cannot keep up
# with, so the 8-item channel fills and the ISR's try_send refuses).
t=5000; x=12345; n=0
while [ $n -lt 400 ]; do
	echo "at ${t}us: GPIO3 low"
	echo "at $((t + 2))us: GPIO3 z"
	n=$((n + 1))
	x=$(( (x * 1103515245 + 12345) % 2147483648 ))
	if [ $((n % 50)) -lt 24 ] && [ $((n / 50 % 2)) -eq 1 ]; then
		t=$((t + 4))
	else
		t=$((t + 9 + (x / 65536) % 128))
	fi
done
