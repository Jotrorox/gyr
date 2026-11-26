// std.net's DHCP client on a host (docs/net.md §14): the OS has the
// host's addresses, so there is no client to turn on.

// The host keeps the address it has (net.host.mt's addr()).
pub fn dhcp() {}

// Seconds of the lease left: the OS's, for ever as far as the program sees.
pub fn lease() -> u32 { 0xFFFF_FFFF }
