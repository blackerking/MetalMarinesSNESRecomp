/* See mm_png.h. */
#include "mm_png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The runtime's copy (desktop/glsl_shader.c) is not part of this build, and
 * STB_IMAGE_STATIC keeps this one from meeting it if it ever is. */
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 4096
#include "../snesrecomp/third_party/stb/stb_image.h"

uint8_t *MmPngLoadRgba(const char *path, int *w, int *h) {
  int n = 0;
  return stbi_load(path, w, h, &n, 4);
}

static uint32_t crc_table[256];
static bool crc_ready;

static uint32_t crc(uint32_t c, const uint8_t *d, size_t n) {
  if (!crc_ready) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t v = i;
      for (int k = 0; k < 8; k++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
      crc_table[i] = v;
    }
    crc_ready = true;
  }
  for (size_t i = 0; i < n; i++) c = crc_table[(c ^ d[i]) & 0xff] ^ (c >> 8);
  return c;
}

static void be32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static bool chunk(FILE *f, const char *type, const uint8_t *data, size_t n) {
  uint8_t head[8];
  be32(head, (uint32_t)n);
  memcpy(head + 4, type, 4);
  uint32_t c = crc(0xffffffffu, head + 4, 4);
  c = crc(c, data, n) ^ 0xffffffffu;
  uint8_t tail[4];
  be32(tail, c);
  return fwrite(head, 1, 8, f) == 8 && (n == 0 || fwrite(data, 1, n, f) == n) &&
         fwrite(tail, 1, 4, f) == 4;
}

bool MmPngWriteRgba(const char *path, int w, int h, const uint8_t *rgba) {
  if (w <= 0 || h <= 0 || !rgba) return false;
  const size_t row = (size_t)w * 4 + 1;               /* filter byte + pixels */
  const size_t raw = row * (size_t)h;
  const size_t blocks = (raw + 65534) / 65535;
  const size_t zlen = 2 + raw + blocks * 5 + 4;
  uint8_t *z = malloc(zlen);
  uint8_t *src = malloc(raw);
  if (!z || !src) { free(z); free(src); return false; }
  for (int y = 0; y < h; y++) {
    src[(size_t)y * row] = 0;                         /* filter: none */
    memcpy(src + (size_t)y * row + 1, rgba + (size_t)y * w * 4, (size_t)w * 4);
  }
  size_t o = 0;
  z[o++] = 0x78; z[o++] = 0x01;                       /* deflate, 32K window */
  uint32_t a = 1, b = 0;
  for (size_t done = 0; done < raw;) {
    const size_t n = raw - done < 65535 ? raw - done : 65535;
    z[o++] = done + n == raw ? 1 : 0;                 /* final block? stored */
    z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8);
    z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
    memcpy(z + o, src + done, n);
    for (size_t i = 0; i < n; i++) {
      a = (a + src[done + i]) % 65521;
      b = (b + a) % 65521;
    }
    o += n;
    done += n;
  }
  be32(z + o, b << 16 | a);
  o += 4;
  uint8_t ihdr[13];
  be32(ihdr, (uint32_t)w);
  be32(ihdr + 4, (uint32_t)h);
  ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;   /* 8-bit RGBA */
  FILE *f = fopen(path, "wb");
  bool ok = f != NULL;
  if (ok) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    ok = fwrite(sig, 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, sizeof ihdr) &&
         chunk(f, "IDAT", z, o) && chunk(f, "IEND", NULL, 0);
    ok = fclose(f) == 0 && ok;
  }
  free(z);
  free(src);
  return ok;
}
