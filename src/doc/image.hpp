#pragma once

#include "doc/doc.hpp"
#include <string>

namespace ui {

enum ImageFormat {
  FORMAT_PNG,
  FORMAT_JPEG,
  FORMAT_AVIF,
  FORMAT_WEBP,
  FORMAT_JXL_NAKED,
  FORMAT_JXL,
  FORMAT_UNKNOWN
};

struct ImageMeta {
  DocKind kind = DocKind::DOC_IMAGE;
  ImageFormat format;
  long present_mask;
  long field_count = 9;

  int w_px;
  int h_px;
  time_t created_at;
  long size_bytes;
  float res_x;
  float res_y;
  std::string res_units;
  std::string camera_model_name;
  std::string colorspace;
};

ImageFormat detect_format(unsigned char *buf, ssize_t size);

} // namespace ui
