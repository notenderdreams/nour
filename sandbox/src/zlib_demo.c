#include <stdio.h>
#include <string.h>
#include <zlib.h>

int main(void)
{
	const char *text = "nour nour nour nour nour nour nour nour nour nour";
	unsigned char packed[128];
	uLongf packed_len = sizeof(packed);
	if (compress(packed, &packed_len, (const Bytef *)text, strlen(text)) != Z_OK) {
		return 1;
	}

	char back[128];
	uLongf back_len = sizeof(back);
	if (uncompress((Bytef *)back, &back_len, packed, packed_len) != Z_OK) {
		return 1;
	}
	back[back_len] = '\0';
	printf("zlib %s: %zu -> %lu bytes, round trip %s\n", zlibVersion(), strlen(text),
		   (unsigned long)packed_len, strcmp(text, back) == 0 ? "ok" : "BROKEN");
	return 0;
}
