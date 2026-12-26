/* See jpeg_join.h. */
#include <stdlib.h>
#include <string.h>

#include "jpeg_join.h"

/* The headers of a JPEG stream, up to its first scan. The marks of JFIF and of Adobe
 * are left out: both say what the colours are, and the container knows better
 * (Aperio stores RGB with nothing that says so). Returns where the scan starts, 0 if
 * it is damaged. A stream of tables ends without a scan. */
static size_t copy_headers(const uint8_t *d, size_t size, uint8_t *to, size_t *n)
{
	size_t at = 2;

	if (size < 4 || d[0] != 0xFF || d[1] != 0xD8)
		return 0;
	while (at + 4 <= size && d[at] == 0xFF)
	{
		const uint8_t m = d[at + 1];
		size_t length;
		if (m == 0xFF) /* filling */
		{
			at++;
			continue;
		}
		if (m == 0xDA || m == 0xD9)
			return at;
		length = 2 + ((size_t)d[at + 2] << 8 | d[at + 3]);
		if (length < 4 || length > size - at)
			return 0;
		if (m != 0xE0 && m != 0xEE)
		{
			memcpy(to + *n, d + at, length);
			*n += length;
		}
		at += length;
	}
	return at + 2 <= size && d[at] == 0xFF && d[at + 1] == 0xD9 ? at : 0;
}

uint8_t *jpeg_join(const uint8_t *tables, size_t ntables, const uint8_t *data, size_t size, int plain, size_t *length)
{
	static const uint8_t start[] = {0xFF, 0xD8, 0xFF, 0xEE, 0, 14, 'A', 'd', 'o', 'b', 'e', 0, 100, 0, 0, 0, 0};
	uint8_t *to = (uint8_t *)malloc(sizeof(start) + 1 + ntables + size);
	size_t n = sizeof(start) + 1, scan;

	if (!to)
		return NULL;
	memcpy(to, start, sizeof(start));
	to[sizeof(start)] = !plain;
	if (ntables > 4)
	{
		const size_t before = n;
		if (!copy_headers(tables, ntables, to, &n))
			n = before;
	}
	scan = copy_headers(data, size, to, &n);
	if (!scan)
	{
		free(to);
		return NULL;
	}
	memcpy(to + n, data + scan, size - scan);
	*length = n + size - scan;
	return to;
}
