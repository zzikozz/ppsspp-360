#pragma once

typedef unsigned char u8;
typedef unsigned short int u16;
typedef unsigned int u32;

/* The KIRK command headers (KIRK_CMD1_HEADER, KIRK_AES128CBC_HEADER,
   KIRK_SHA1_HEADER) are little-endian structures overlaid on bytes taken
   straight out of a PRX, and their CMAC/SHA checks hash those bytes as they
   are. So the integer fields have to be converted when read - rewriting them in
   the buffer would change the hashed bytes and fail the signature check.
   A no-op on a little-endian host. */
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
static inline u32 kirk_le32(u32 v) {
	return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
		((v >> 8) & 0x0000FF00u) | ((v >> 24) & 0x000000FFu);
}
#else
static inline u32 kirk_le32(u32 v) { return v; }
#endif

