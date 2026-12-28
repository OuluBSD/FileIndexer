#include <Core/Core.h>
#include <FileIndex/FileIndex.h>

using namespace Upp;

struct HashVector {
	const char *name;
	int64       size;
	int64       expected;
};

// Expected values computed with the Python prototype's utils.compute_filename_size_hash.
static const HashVector HASH_VECTORS[] = {
	{ "README.md",                                     0,              -2980681147073167360LL },
	{ "archive.tar.gz",                             1024,              -1604396213220670464LL },
	{ "photo IMG_0001.JPEG",                  12345678,               6218521468141855054LL },
	{ "Suomi_\xc3\xa4\xc3\xb6.mp3",                     42,               -230950239865929686LL },
	{ "a",                                            1,              -4457536386588737535LL },
	{ "",                                             0,               4803647734886170624LL },
	{ "long-filename-with-dashes-and_numbers-9.txt", 1099511627776LL,  -677499484279668736LL },
};

#define VECTOR_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

CONSOLE_APP_MAIN
{
	int failures = 0;

	for(int i = 0; i < VECTOR_COUNT(HASH_VECTORS); i++) {
		int64 got = FileIndex::HashNameSize(HASH_VECTORS[i].name, HASH_VECTORS[i].size);
		if(got != HASH_VECTORS[i].expected) {
			failures++;
			printf("HASH MISMATCH #%d: %s size=%lld expected=%lld got=%lld\n",
			       i + 1, HASH_VECTORS[i].name,
			       (long long)HASH_VECTORS[i].size,
			       (long long)HASH_VECTORS[i].expected, (long long)got);
		}
	}

	if(failures == 0)
		printf("OK: %d hash vectors match the Python prototype\n", VECTOR_COUNT(HASH_VECTORS));
	else
		printf("FAILED: %d/%d hash vectors mismatch\n", failures, VECTOR_COUNT(HASH_VECTORS));
	if(failures)
		Exit(1);
}