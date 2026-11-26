#pragma once

#include "doc/doc.hpp"

#include <cstddef>
#include <cstdint>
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

enum MetaField : uint16_t {
  META_HAS_DOCNAME = 0x1,
  META_HAS_RESOLUTION = 0x1000,
  META_HAS_CAMMAKE = 0x2,
  META_HAS_CAMMODEL = 0x4,
  META_HAS_LENSMAKE = 0x8,
  META_HAS_LENSMODEL = 0x10,
  META_HAS_FOCALLENGTH = 0x20,
  META_HAS_CREATED = 0x40,
  META_HAS_CREATED_TZ = 0x80,
  META_HAS_MODIFIED = 0x100,
  META_HAS_MODIFIED_TZ = 0x200,
  META_HAS_LAT = 0x400,
  META_HAS_LON = 0x800,
};

struct ImageMeta {
  DocKind kind = DocKind::DOC_IMAGE;
  ImageFormat format;

  long size_bytes;
  int w_px;
  int h_px;

  std::vector<std::pair<std::string, std::string>> comments; // tEXt, iTXt, etc.

  uint16_t fieldmask = 0;
  std::string document_name;  // 0x010d
  float res_x_ppi;            // 0x011a, unit 0x0128
  float res_y_ppi;            // 0x011b, unit 0x0128
  std::string camera_make;    // 0x010f
  std::string camera_model;   // 0x0110
  std::string lens_make;      // 0xa433
  std::string lens_model;     // 0xa434
  uint16_t focal_length_35mm; // 0xa405
  time_t created_at;          // 0x9003, fallback 0x9004
  time_t created_at_tz;       // 0x9003::0x9011, 0x9004::0x9012
  time_t modified_at;         // 0x0132
  time_t modified_at_tz;      // 0x9010
  double lat;                 // 0x0002, sign 0x0001
  double lon;                 // 0x0004, sign 0x0003
};

ImageFormat detect_format(const unsigned char *buf, size_t size);
bool can_decode(ImageFormat format);
const char *format_name(ImageFormat format);

} // namespace ui
