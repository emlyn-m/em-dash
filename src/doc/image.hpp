#pragma once

#include "doc/doc.hpp"

#include <cstddef>
#include <ctime>

namespace ui {

enum ImageFormat {
  FORMAT_PNG,
  FORMAT_JPEG,
  FORMAT_GIF,
  FORMAT_BMP,
  FORMAT_TIFF,
  FORMAT_PNM,

  FORMAT_PSD,
  FORMAT_JPX,
  FORMAT_JBIG2,
  FORMAT_AVIF,
  FORMAT_WEBP,
  FORMAT_JXL_NAKED,
  FORMAT_JXL,
  FORMAT_UNKNOWN
};

struct ImageMeta {
  DocKind kind = DocKind::DOC_IMAGE;
  ImageFormat format;

  long size_bytes;
  int w_px;
  int h_px;
};

ImageFormat detect_format(const unsigned char *buf, size_t size);
bool can_decode(ImageFormat format);
const char *format_name(ImageFormat format);

} // namespace ui
