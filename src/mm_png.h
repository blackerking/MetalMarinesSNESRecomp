/* A PNG writer small enough to carry: 8-bit RGBA, deflate's stored blocks
 * (no compression), CRC-32 and Adler-32. For exporting graphics a person
 * edits and the game later loads back; size does not matter there. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* rgba is w * h * 4 bytes, rows top to bottom. */
bool MmPngWriteRgba(const char *path, int w, int h, const uint8_t *rgba);

/* Any PNG a paint program writes, as 8-bit RGBA (stb_image, compiled here
 * static). NULL when the file is missing or unreadable; free with free(). */
uint8_t *MmPngLoadRgba(const char *path, int *w, int *h);
