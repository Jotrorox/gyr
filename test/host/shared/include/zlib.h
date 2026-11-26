/* crc32 as <zlib.h> declares it (zlib 1.2), with its types: what use c.zlib
 * makes a Mote module of (docs/bindgen.md), for libz through [c] shared. */
typedef unsigned char Bytef;
typedef unsigned int uInt;
typedef unsigned long uLong;

uLong crc32(uLong crc, const Bytef *buf, uInt len);
