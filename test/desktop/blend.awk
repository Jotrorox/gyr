# Linux Vulkan and Metal can round an 8-bit blended channel differently.
# Compare the affected channels to within one step. Everything else,
# including the sampled coordinates, alpha, line count and order, is exact.
BEGIN {
    rounded["ghost"] = 8
    rounded["selection_wash"] = rounded["editor_selection"] = 6
}
NR == FNR { expected[FNR] = $0; count = FNR; next }
$0 == expected[FNR] { next }
{
    channel = rounded[$2]
    if (!channel || $1 != "gui.check" || $3 != "at" || NF != 9) exit 1
    split(expected[FNR], fields)
    if ($channel !~ /^[0-9]+$/ || fields[channel] !~ /^[0-9]+$/) exit 1
    delta = $channel - fields[channel]
    if (delta < -1 || delta > 1) exit 1
    $channel = fields[channel]
    if ($0 != expected[FNR]) exit 1
}
END { if (FNR != count || NR != count * 2) exit 1 }
