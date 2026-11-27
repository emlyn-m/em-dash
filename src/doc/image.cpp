#include "doc/image.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <cairo.h>

#include <algorithm>
#include <thread>

namespace ui {

namespace {

ImageMeta g_metadata;
Raster g_raster;
int g_w = 0, g_h = 0;

bool decode(const std::string &path, int max_w, int max_h, Raster &out) {
  cairo_surface_t *src = cairo_image_surface_create_from_png(path.c_str());
  if (cairo_surface_status(src)) {
    LOG(PRI_ERR, "image: %s: %s\n", path.c_str(),
        cairo_status_to_string(cairo_surface_status(src)));
    cairo_surface_destroy(src);
    return false;
  }
  const int sw = cairo_image_surface_get_width(src);
  const int sh = cairo_image_surface_get_height(src);
  const double s = std::min((double)max_w / sw, (double)max_h / sh);
  out.w = std::max(1, (int)(sw * s));
  out.h = std::max(1, (int)(sh * s));
  auto buf = std::make_shared<std::vector<unsigned char>>(
      static_cast<size_t>(out.w) * out.h * 4);
  out.bgrx = buf;

  cairo_surface_t *dst = cairo_image_surface_create_for_data(
      buf->data(), CAIRO_FORMAT_RGB24, out.w, out.h, out.w * 4);
  cairo_t *cr = cairo_create(dst);
  cairo_set_source_rgb(cr, 1, 1, 1);
  cairo_paint(cr);
  cairo_scale(cr, s, s);
  cairo_set_source_surface(cr, src, 0, 0);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(dst);
  cairo_surface_destroy(src);
  return true;
}

void populate_metadata(const std::string &path) {}

struct ImageBackend : doc_detail::Backend {
  void start(int w, int h) override {
    g_w = w;
    g_h = h;
  }

  void request(unsigned gen, const std::string &path, int,
               bool reopen) override {
    if (!reopen) {
      doc_detail::finish(gen, 1, nullptr, true, nullptr);
      return;
    }
    g_raster = Raster{};
    std::thread([gen, path, w = g_w, h = g_h] {
      Raster r;
      bool ok = decode(path, w, h, r);
      populate_metadata(path);
      post_to_main([gen, ok, r = std::move(r)] {
        doc_detail::finish(gen, 1, &g_metadata, ok, [&] { g_raster = r; });
      });
    }).detach();
  }

  void close() override { g_raster = Raster{}; }
};

} // namespace

namespace doc_detail {
Backend &image_backend() {
  static ImageBackend b;
  return b;
}
} // namespace doc_detail

const Raster &image_raster() { return g_raster; }

ImageFormat detect_format(unsigned char *buf, ssize_t size) {
  return ImageFormat::FORMAT_UNKNOWN;
}

} // namespace ui
