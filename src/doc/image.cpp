#include "doc/image.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <cairo.h>
#include <mupdf/fitz.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace ui {

namespace {

ImageMeta g_metadata;
Raster g_raster;
int g_w = 0, g_h = 0;

using Surface = std::unique_ptr<cairo_surface_t, void (*)(cairo_surface_t *)>;

Surface no_surface() { return Surface(nullptr, cairo_surface_destroy); }

Surface new_surface(int w, int h) {
  Surface s(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h),
            cairo_surface_destroy);
  if (cairo_surface_status(s.get()))
    return no_surface();
  cairo_surface_flush(s.get());
  return s;
}

// Source pixel space -> display space.
struct Orient {
  cairo_matrix_t m;
  int w, h;

  Orient(int sw, int sh) : w(sw), h(sh) { cairo_matrix_init_identity(&m); }

  void then(double xx, double yx, double xy, double yy, double x0, double y0,
            bool swaps) {
    cairo_matrix_t t;
    cairo_matrix_init(&t, xx, yx, xy, yy, x0, y0);
    cairo_matrix_multiply(&m, &m, &t);
    if (swaps)
      std::swap(w, h);
  }
  void rotate_cw(int quarters) {
    for (int i = 0; i < (quarters & 3); i++)
      then(0, 1, -1, 0, h, 0, true);
  }
  void flip_h() { then(-1, 0, 0, 1, w, 0, false); }
  void flip_v() { then(1, 0, 0, -1, 0, h, false); }
};

struct Decoded {
  Surface surf = no_surface();
  int src_w = 0, src_h = 0;
  // relative to surface
  Orient orient{0, 0};
};

std::pair<int, int> fit(int sw, int sh, int max_w, int max_h) {
  const double s = std::min({1.0, (double)max_w / sw, (double)max_h / sh});
  return {std::max(1, (int)(sw * s)), std::max(1, (int)(sh * s))};
}

// fz_try is setjmp/longjmp - see mupdf.cpp. Everything with a destructor
// lives outside it.
bool decode_mupdf(const std::vector<unsigned char> &data, int max_w, int max_h,
                  Decoded &out) {
  fz_context *ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
  if (!ctx)
    return false;
  fz_buffer *buf = nullptr;
  fz_image *img = nullptr;
  fz_pixmap *pix = nullptr, *bgr = nullptr;
  int orientation = 0;
  bool ok = false;
  fz_var(buf);
  fz_var(img);
  fz_var(pix);
  fz_var(bgr);
  fz_try(ctx) {
    buf = fz_new_buffer_from_shared_data(ctx, data.data(), data.size());
    img = fz_new_image_from_buffer(ctx, buf);
    orientation = fz_image_orientation(ctx, img);
    // Lets mupdf pick a cheaper subsampled decode (e.g. JPEG's 1/2..1/8 DCT).
    const bool swaps = orientation % 2 == 0 && orientation != 0;
    auto [w, h] = swaps ? fit(img->h, img->w, max_w, max_h)
                        : fit(img->w, img->h, max_w, max_h);
    fz_matrix ctm = swaps ? fz_scale(h, w) : fz_scale(w, h);
    int pw, ph;
    pix = fz_get_pixmap_from_image(ctx, img, nullptr, &ctm, &pw, &ph);
    bgr = fz_convert_pixmap(ctx, pix, fz_device_bgr(ctx), nullptr, nullptr,
                            fz_default_color_params, 1);
    ok = true;
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "image: mupdf: %s\n", fz_caught_message(ctx));
    fz_ignore_error(ctx);
  }

  if (ok) {
    out.src_w = img->w;
    out.src_h = img->h;
    const int w = bgr->w, h = bgr->h, n = bgr->n;
    ok = bool(out.surf = new_surface(w, h));
    if (ok) {
      unsigned char *px = cairo_image_surface_get_data(out.surf.get());
      const int stride = cairo_image_surface_get_stride(out.surf.get());
      for (int y = 0; y < h; y++) {
        const unsigned char *s = bgr->samples + (size_t)y * bgr->stride;
        unsigned char *d = px + (size_t)y * stride;
        for (int x = 0; x < w; x++, s += n, d += 4) {
          d[0] = s[0];
          d[1] = s[1];
          d[2] = s[2];
          d[3] = bgr->alpha ? s[3] : 255;
        }
      }
      cairo_surface_mark_dirty(out.surf.get());
      // mupdf's numbering, not EXIF's: 1-4 ccw quarter turns, 5-8 the same
      // after a horizontal flip.
      out.orient = Orient(w, h);
      if (orientation >= 1 && orientation <= 8) {
        if (orientation >= 5)
          out.orient.flip_h();
        out.orient.rotate_cw(4 - (orientation - 1) % 4);
      }
    }
  }
  fz_drop_pixmap(ctx, bgr);
  fz_drop_pixmap(ctx, pix);
  fz_drop_image(ctx, img);
  fz_drop_buffer(ctx, buf);
  fz_drop_context(ctx);
  return ok;
}

bool read_file(const std::string &path, std::vector<unsigned char> &out) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return false;
  unsigned char chunk[1 << 16];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
    out.insert(out.end(), chunk, chunk + n);
  const bool ok = !ferror(f);
  fclose(f);
  return ok;
}

bool decode(const std::string &path, int max_w, int max_h, Raster &out,
            ImageMeta &meta) {
  std::vector<unsigned char> data;
  if (!read_file(path, data)) {
    LOG(PRI_ERR, "image: can't read %s\n", path.c_str());
    return false;
  }
  meta.size_bytes = data.size();
  meta.format = detect_format(data.data(), data.size());

  if (!can_decode(meta.format))
    return false;

  Decoded d;
  bool ok = decode_mupdf(data, max_w, max_h, d);
  if (!ok)
    return false;
  meta.w_px = d.src_w;
  meta.h_px = d.src_h;

  const double s =
      std::min((double)max_w / d.orient.w, (double)max_h / d.orient.h);
  out.w = std::max(1, (int)(d.orient.w * s));
  out.h = std::max(1, (int)(d.orient.h * s));
  auto buf = std::make_shared<std::vector<unsigned char>>(
      static_cast<size_t>(out.w) * out.h * 4);
  out.bgrx = buf;

  cairo_surface_t *dst = cairo_image_surface_create_for_data(
      buf->data(), CAIRO_FORMAT_RGB24, out.w, out.h, out.w * 4);
  cairo_t *cr = cairo_create(dst);
  cairo_set_source_rgb(cr, 1, 1, 1);
  cairo_paint(cr);
  cairo_scale(cr, s, s);
  cairo_transform(cr, &d.orient.m);
  cairo_set_source_surface(cr, d.surf.get(), 0, 0);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(dst);
  return true;
}

struct ImageBackend : doc_detail::Backend {
  void start(int w, int h) override {
    g_w = w;
    g_h = h;
  }

  void request(unsigned gen, const std::string &path, int,
               bool reopen) override {
    if (!reopen) {
      doc_detail::finish(gen, 1, &g_metadata, true, nullptr);
      return;
    }
    g_raster = Raster{};
    std::thread([gen, path, w = g_w, h = g_h] {
      Raster r;
      ImageMeta meta{};
      bool ok = decode(path, w, h, r, meta);

      post_to_main([gen, ok, meta = std::move(meta), r = std::move(r)] {
        doc_detail::finish(gen, 1, &g_metadata, ok, [&] {
          g_raster = r;
          g_metadata = meta;
        });
      });
    }).detach();
  }

  void close() override { g_raster = Raster{}; }
};

uint32_t be32(const unsigned char *p) {
  return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

} // namespace

namespace doc_detail {
Backend &image_backend() {
  static ImageBackend b;
  return b;
}
} // namespace doc_detail

const Raster &image_raster() { return g_raster; }

ImageFormat detect_format(const unsigned char *buf, size_t n) {
  auto at = [&](size_t off, const char *magic, size_t len) {
    return n >= off + len && !memcmp(buf + off, magic, len);
  };

  if (at(0, "\x89PNG\r\n\x1a\n", 8))
    return FORMAT_PNG;
  if (at(0, "\xff\xd8\xff", 3))
    return FORMAT_JPEG;
  if (at(0, "GIF87a", 6) || at(0, "GIF89a", 6))
    return FORMAT_GIF;
  if (at(0, "RIFF", 4) && at(8, "WEBP", 4))
    return FORMAT_WEBP;
  if (at(0, "II*\0", 4) || at(0, "MM\0*", 4))
    return FORMAT_TIFF;
  if (at(0, "8BPS", 4))
    return FORMAT_PSD;
  if (at(0, "\x97JB2\r\n\x1a\n", 8))
    return FORMAT_JBIG2;
  if (at(0, "\xff\x0a", 2))
    return FORMAT_JXL_NAKED;
  if (at(0, "\0\0\0\x0cJXL \r\n\x87\n", 12))
    return FORMAT_JXL;
  if (at(0, "\0\0\0\x0cjP  \r\n\x87\n", 12) || at(0, "\xff\x4f\xff\x51", 4))
    return FORMAT_JPX;

  if (at(4, "ftyp", 4)) {
    const size_t end = std::min<size_t>(be32(buf), n);
    for (size_t off = 8; off + 4 <= end; off += off == 8 ? 8 : 4)
      if (at(off, "avif", 4) || at(off, "avis", 4))
        return FORMAT_AVIF;
  }

  // The weak magics: "BM" and "P<n>" are plausible starts of a text file, so
  // check a little more structure.
  if (at(0, "BM", 2) && n >= 18 && !memcmp(buf + 6, "\0\0\0\0", 4)) {
    const uint32_t dib =
        buf[14] | buf[15] << 8 | buf[16] << 16 | (uint32_t)buf[17] << 24;
    if (dib == 12 || dib == 40 || dib == 52 || dib == 56 || dib == 64 ||
        dib == 108 || dib == 124)
      return FORMAT_BMP;
  }
  if (n >= 3 && buf[0] == 'P' &&
      ((buf[1] >= '1' && buf[1] <= '7') || buf[1] == 'f' || buf[1] == 'F') &&
      isspace(buf[2])) {
    size_t i = 2;
    while (i < n && (isspace(buf[i]) || buf[i] == '#')) {
      if (buf[i] == '#')
        while (i < n && buf[i] != '\n')
          i++;
      else
        i++;
    }
    if (i < n && (buf[1] == '7' ? isupper(buf[i]) : isdigit(buf[i])))
      return FORMAT_PNM;
  }

  return FORMAT_UNKNOWN;
}

bool can_decode(ImageFormat format) {
  return format == FORMAT_PNG || format == FORMAT_JPEG ||
         format == FORMAT_GIF || format == FORMAT_BMP ||
         format == FORMAT_TIFF || format == FORMAT_PNM;
}

const char *format_name(ImageFormat format) {
  switch (format) {
  case FORMAT_PNG:
    return "PNG";
  case FORMAT_JPEG:
    return "JPEG";
  case FORMAT_GIF:
    return "GIF";
  case FORMAT_BMP:
    return "BMP";
  case FORMAT_TIFF:
    return "TIFF";
  case FORMAT_PNM:
    return "PNM";
  case FORMAT_PSD:
    return "PSD";
  case FORMAT_JPX:
    return "JPEG 2000";
  case FORMAT_JBIG2:
    return "JBIG2";
  case FORMAT_AVIF:
    return "AVIF";
  case FORMAT_WEBP:
    return "WEBP";
  case FORMAT_JXL_NAKED:
    return "JPEG XL (unboxed)";
  case FORMAT_JXL:
    return "JPEG XL (ISOBMFF)";
  case FORMAT_UNKNOWN:
    break;
  }
  return "unknown";
}

} // namespace ui
