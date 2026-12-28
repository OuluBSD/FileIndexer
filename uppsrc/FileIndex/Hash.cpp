#include "FileIndex.h"

#include <stdio.h>

namespace Upp {

namespace FileIndex {

static const uint32 *Crc32Table()
{
	static uint32 table[256];
	static bool initialized = false;
	if(!initialized) {
		for(int i = 0; i < 256; i++) {
			uint32 c = (uint32)i;
			for(int k = 0; k < 8; k++)
				c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
			table[i] = c;
		}
		initialized = true;
	}
	return table;
}

uint32 Crc32Zlib(const void *data, size_t len)
{
	const uint32 *t = Crc32Table();
	const uint8_t *p = (const uint8_t *)data;
	uint32 crc = 0xFFFFFFFFu;
	while(len-- > 0)
		crc = t[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return crc ^ 0xFFFFFFFFu;
}

int64 HashNameSize(const char *utf8_filename, int64 size)
{
	char numbuf[24];
	int n = snprintf(numbuf, sizeof(numbuf), "%lld", (long long)size);
	if(n <= 0)
		numbuf[0] = '\0';

	String key(utf8_filename ? utf8_filename : "");
	key += ':';
	key += numbuf;

	uint32 crc = Crc32Zlib(key, key.GetLength()); // String converts to const void*
	uint64 val = ((uint64)crc << 32) | ((uint64)size & 0xFFFFFFFFull);
	// Two's-complement reinterpretation of the unsigned bits — identical to the
	// prototype's "if val >= 2^63: val -= 2^64" signed conversion.
	return static_cast<int64>(val);
}

}

}