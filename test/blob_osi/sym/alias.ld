/* An alias names another definition, before or after it; one that names
 * nothing defines nothing. A later definition replaces an earlier one. */
PROVIDE ( crc32_update = rom_crc );
rom_crc = 0x40000000;
rom_crc = 0x40005678;
PROVIDE ( dangling = nothing_defines_this );
