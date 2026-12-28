#define _GNU_SOURCE
#include "../mac/err_shared.h"
#include <png.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static _Thread_local struct {
  uint8_t *data;
  uint64_t len, id;
} images[64];
static _Thread_local uint64_t next = 64;
static _Thread_local char error[BS_ERROR_CAP];

uint64_t bloodshot_media_last_error(uint8_t *p, uint64_t n) {
  if (!error[0])
    bs_err_set(error, sizeof error, "unsupported Linux media operation");
  uint64_t size = bs_err_copy(error, sizeof error, p, n);
  error[0] = 0;
  return size;
}
uint64_t bs_linux_error(const char *);
#include <cairo/cairo.h>
#include <libexif/exif-data.h>
#include <math.h>

static uint64_t store(uint8_t *pixels, uint32_t w, uint32_t h, uint64_t *meta) {
  for (unsigned i = 0; i < 64; i++) {
    if (images[i].data)
      continue;
    images[i].data = pixels;
    images[i].len = 4ull * w * h;
    images[i].id = next + i;
    next += 64;
    meta[0] = w;
    meta[1] = h;
    meta[2] = images[i].len;
    return images[i].id;
  }
  free(pixels);
  return bs_linux_error("image slot limit");
}

static unsigned orientation(const uint8_t *data, size_t size) {
  unsigned result = 1;
  if (size < 20 || png_sig_cmp(data, 0, 8))
    return 0;
  for (size_t pos = 8; pos <= size - 12;) {
    uint32_t n = png_get_uint_32(data + pos);
    if (n > size - pos - 12)
      return 0;
    const uint8_t *tag = data + pos + 4;
    if (!memcmp(tag, "IEND", 4))
      return n ? 0 : result;
    if (!memcmp(tag, "eXIf", 4) && n <= 65535) {
      // PNG eXIf starts at the TIFF header. libexif expects the APP1 prefix.
      uint8_t *block = malloc(n + 6);
      if (!block)
        return 0;
      memcpy(block, "Exif\0\0", 6);
      memcpy(block + 6, tag + 4, n);
      ExifData *ex = exif_data_new_from_data(block, n + 6);
      free(block);
      if (ex) {
        ExifEntry *e = exif_data_get_entry(ex, EXIF_TAG_ORIENTATION);
        if (e && e->data && e->size >= 2)
          result = exif_get_short(e->data, exif_data_get_byte_order(ex));
        exif_data_unref(ex);
      }
    }
    pos += (size_t)12 + n;
  }
  return 0;
}
typedef struct {
  const uint8_t *data;
  size_t size, pos;
} PngMemory;

static void png_memory_read(png_structp png, png_bytep out, png_size_t len) {
  PngMemory *mem = png_get_io_ptr(png);
  if (!mem || len > mem->size - mem->pos)
    png_error(png, "truncated PNG");
  memcpy(out, mem->data + mem->pos, len);
  mem->pos += len;
}

static uint8_t u16_to_u8(uint8_t hi, uint8_t lo) {
  uint32_t s = ((uint32_t)hi << 8) | lo;
  return (uint8_t)((s * 255u + 32767u) / 65535u);
}

// Detects 16-bit grayscale/RGB/GA/RGBA PNGs. Untagged and sRGB ones use the
// custom rounding path below for parity with flash_limit.blood; gAMA/iCCP
// color-managed PNGs fall back to libpng's simplified read path instead.
static bool png_is_16bit(const uint8_t *data, size_t size) {
  if (size < 33 || png_sig_cmp(data, 0, 8) ||
      png_get_uint_32(data + 8) != 13 || memcmp(data + 12, "IHDR", 4))
    return false;
  uint8_t depth = data[24], color = data[25];
  return depth == 16 && (color == 0 || color == 2 || color == 4 || color == 6);
}

static void convert_row16(const uint8_t *src, uint8_t *dst, png_uint_32 w,
                          int channels) {
  for (png_uint_32 x = 0; x < w; x++) {
    const uint8_t *p = src + (size_t)x * (size_t)channels * 2;
    uint8_t *q = dst + (size_t)x * 4;
    if (channels >= 3) {
      q[0] = u16_to_u8(p[0], p[1]);
      q[1] = u16_to_u8(p[2], p[3]);
      q[2] = u16_to_u8(p[4], p[5]);
      q[3] = channels == 4 ? u16_to_u8(p[6], p[7]) : 255u;
    } else {
      uint8_t g = u16_to_u8(p[0], p[1]);
      q[0] = g;
      q[1] = g;
      q[2] = g;
      q[3] = channels == 2 ? u16_to_u8(p[2], p[3]) : 255u;
    }
  }
}

static bool decode_png16(const uint8_t *data, size_t size, unsigned *wp,
                         unsigned *hp, uint8_t **out, bool *fallback) {
  *fallback = false;
  png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  if (!png)
    return false;
  png_infop info = png_create_info_struct(png);
  if (!info) {
    png_destroy_read_struct(&png, NULL, NULL);
    return false;
  }
  PngMemory mem = {data, size, 0};
  uint8_t *volatile pixels = NULL, *volatile raw = NULL, *volatile row = NULL;
  png_bytep *volatile rows = NULL;
  bool ok = false;
  if (setjmp(png_jmpbuf(png)))
    goto done;
  png_set_read_fn(png, &mem, png_memory_read);
  png_read_info(png, info);
  png_uint_32 w = 0, h = 0;
  int depth = 0, color = 0, interlace = 0, compression = 0, filter = 0;
  png_get_IHDR(png, info, &w, &h, &depth, &color, &interlace, &compression,
               &filter);
  if (depth != 16 || (color != 0 && color != 2 && color != 4 && color != 6) ||
      !w || !h || (uint64_t)w * h > 33554432)
    goto done;
  if (png_get_valid(png, info, PNG_INFO_iCCP)) {
    *fallback = true;
    goto done;
  }
  if (png_get_valid(png, info, PNG_INFO_gAMA)) {
    double gamma = 0.45455;
    png_get_gAMA(png, info, &gamma);
    if (fabs(gamma - 0.45455) > 1e-4) {
      *fallback = true;
      goto done;
    }
  }
  int channels = color == 0 ? 1 : color == 2 ? 3 : color == 4 ? 2 : 4;
  if (png_get_valid(png, info, PNG_INFO_tRNS) &&
      (color == 0 || color == 2)) {
    png_set_tRNS_to_alpha(png);
    channels++;
  }
  pixels = malloc(4ull * w * h);
  if (!pixels)
    goto done;
  int passes = png_set_interlace_handling(png);
  png_read_update_info(png, info);
  png_size_t rowbytes = png_get_rowbytes(png, info);
  if (rowbytes != (png_size_t)w * (png_size_t)channels * 2)
    goto done;
  if (passes <= 1) {
    row = malloc(rowbytes);
    if (!row)
      goto done;
    for (png_uint_32 y = 0; y < h; y++) {
      png_read_row(png, row, NULL);
      convert_row16(row, pixels + (size_t)y * w * 4, w, channels);
    }
  } else {
    raw = malloc((size_t)h * rowbytes);
    rows = malloc(sizeof(*rows) * (size_t)h);
    if (!raw || !rows)
      goto done;
    for (png_uint_32 y = 0; y < h; y++)
      rows[y] = raw + (size_t)y * rowbytes;
    png_read_image(png, rows);
    for (png_uint_32 y = 0; y < h; y++)
      convert_row16(rows[y], pixels + (size_t)y * w * 4, w, channels);
  }
  png_read_end(png, NULL);
  *wp = w;
  *hp = h;
  *out = pixels;
  pixels = NULL;
  ok = true;
done:
  free(raw);
  free(rows);
  free(row);
  free(pixels);
  png_destroy_read_struct(&png, &info, NULL);
  return ok;
}

uint64_t bloodshot_image_open_slice(const uint8_t *path, uint64_t len,
                                       uint64_t *meta, uint64_t cap) {
  if (!path || !len || len >= 4096 || memchr(path, 0, len) || !meta || cap < 3)
    return 0;
  char name[4096];
  memcpy(name, path, len);
  name[len] = 0;
  FILE *file = fopen(name, "rb");
  if (!file)
    return bs_linux_error("cannot open image");
  struct stat st;
  if (fstat(fileno(file), &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 128 * 1024 * 1024) {
    fclose(file);
    return bs_linux_error("expected a regular image up to 128 MiB");
  }
  size_t size = st.st_size;
  uint8_t *data = malloc(size);
  unsigned turn =
      data && fread(data, 1, size, file) == size ? orientation(data, size) : 0;
  fclose(file);
  png_image im = {.version = PNG_IMAGE_VERSION};
  uint8_t *pixels = NULL, *rot = NULL;
  unsigned w = 0, h = 0;
  if (!turn || turn > 8)
    goto bad;
  bool decoded16 = false;
  if (png_is_16bit(data, size)) {
    bool fallback = false;
    decoded16 = decode_png16(data, size, &w, &h, &pixels, &fallback);
    if (!decoded16 && !fallback)
      goto bad;
  }
  if (!decoded16) {
    if (!png_image_begin_read_from_memory(&im, data, size))
      goto bad;
    im.format = PNG_FORMAT_RGBA;
    w = im.width;
    h = im.height;
    if (!w || !h || (uint64_t)w * h > 33554432)
      goto bad;
    pixels = malloc(4ull * w * h);
    if (!pixels || !png_image_finish_read(&im, NULL, pixels, 0, NULL))
      goto bad;
  }
  if (turn != 1) {
    rot = malloc(4ull * w * h);
    if (!rot)
      goto bad;
    for (unsigned y = 0; y < h; y++)
      for (unsigned x = 0; x < w; x++) {
        unsigned a =
            turn == 2 || turn == 3 || turn == 7 || turn == 8 ? w - 1 - x : x;
        unsigned b =
            turn == 3 || turn == 4 || turn == 6 || turn == 7 ? h - 1 - y : y;
        size_t i = turn < 5 ? b * w + a : a * h + b;
        memcpy(rot + 4 * i, pixels + 4 * (y * w + x), 4);
      }
    free(pixels);
    pixels = rot;
  }
  free(data);
  png_image_free(&im);
  return store(pixels, turn < 5 ? w : h, turn < 5 ? h : w, meta);
bad:
  bs_err_set(error, sizeof error,
             im.message[0] ? im.message
                           : "invalid, truncated or oversized PNG");
  free(data);
  free(pixels);
  png_image_free(&im);
  return 0;
}

// Linux font and drawn equivalents, not system SF symbol artwork. Keep the
// tint straight; the UI sampler handles conversion and premultiplication.
uint64_t bloodshot_sfsymbol_open_slice(const uint8_t *name, uint64_t len,
                                          const float *p, uint64_t n,
                                          uint64_t *meta, uint64_t cap) {
  if (!name || !len || !p || n < 7 || !meta || cap < 3)
    return bs_linux_error("invalid SF Symbol name, parameter or metadata slice");
  const char *glyph = len == 9 && !memcmp(name, "checkmark", 9)   ? "✓"
                      : len == 9 && !memcmp(name, "bolt.fill", 9) ? "ϟ"
                      : len == 9 && !memcmp(name, "star.fill", 9) ? "★"
                                                                  : NULL;
  bool drop = len == 9 && !memcmp(name, "drop.fill", 9);
  if (!glyph && !drop)
    return bs_linux_error("symbol has no Linux equivalent");
  for (int i = 0; i < 7; i++)
    if (!isfinite(p[i]))
      return bs_linux_error("non-finite SF Symbol parameter");
  int side = lroundf(fminf(512, fmaxf(4, p[0])) * fminf(8, fmaxf(1, p[2])));
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_A8, side, side);
  cairo_t *c = cairo_create(surface);
  if (drop) {
    cairo_save(c);
    cairo_scale(c, side, side);
    cairo_move_to(c, .5, .08);
    cairo_curve_to(c, .43, .25, .176, .428, .176, .617);
    cairo_curve_to(c, .176, 1.025, .824, 1.025, .824, .617);
    cairo_curve_to(c, .824, .428, .57, .25, .5, .08);
    cairo_close_path(c);
    cairo_restore(c);
  } else {
    cairo_select_font_face(c, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(c, side * .96);
    cairo_text_extents_t box;
    cairo_text_extents(c, glyph, &box);
    cairo_move_to(c, (side - box.width) / 2 - box.x_bearing,
                  (side - box.height) / 2 - box.y_bearing);
    cairo_text_path(c, glyph);
  }
  cairo_set_source_rgba(c, 1, 1, 1, 1);
  cairo_fill_preserve(c);
  cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
  cairo_set_line_width(c, side * .014 * fminf(8, fmaxf(0, p[1])));
  cairo_stroke(c);
  cairo_surface_flush(surface);
  const uint8_t *alpha = cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface);
  bool cairo_ok = cairo_status(c) == CAIRO_STATUS_SUCCESS &&
                  cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS &&
                  alpha && stride >= side;
  uint8_t *pixels =
      cairo_ok ? malloc(4ull * (size_t)side * (size_t)side) : NULL;
  if (pixels) {
    uint8_t tint[4];
    for (int i = 0; i < 4; i++)
      tint[i] = lroundf(255 * fminf(1, fmaxf(0, p[i + 3])));
    for (int y = 0; y < side; y++)
      for (int x = 0; x < side; x++) {
        uint8_t *q = pixels + 4 * (y * side + x);
        memcpy(q, tint, 3);
        q[3] = (alpha[y * stride + x] * tint[3] + 127) / 255;
      }
  }
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  if (!pixels)
    return bs_linux_error(cairo_ok ? "out of memory rasterising SF Symbol"
                                   : "cannot rasterise SF Symbol");
  return store(pixels, side, side, meta);
}
uint64_t bloodshot_image_copy_slice(uint64_t id, uint8_t *out,
                                       uint64_t cap) {
  unsigned i = id % 64;
  if (!id || !out || images[i].id != id)
    return 0;
  size_t n = cap < images[i].len ? cap : images[i].len;
  memcpy(out, images[i].data, n);
  return n;
}
void bloodshot_image_close(uint64_t id) {
  unsigned i = id % 64;
  if (images[i].id == id) {
    free(images[i].data);
    images[i].data = NULL;
    images[i].id = 0;
  }
}
uint64_t bs_linux_error(const char *s) {
  bs_err_set(error, sizeof error, s);
  return 0;
}
