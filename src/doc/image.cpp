#include "doc/image.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <cairo.h>
#include <cstdlib>
#include <mupdf/fitz.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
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

uint16_t read_u16(const uint8_t *buf, int is_le) {
  return is_le ? (((uint16_t)buf[1] << 8 | (uint16_t)buf[0]))
               : (((uint16_t)buf[0] << 8 | (uint16_t)buf[1]));
}
std::vector<uint32_t> read_u32(const uint8_t *buf, int count, int is_le) {
  std::vector<uint32_t> out;
  for (int i = 0; i < 4 * count; i += 4) {
    out.push_back(
        is_le ? (((uint32_t)buf[i + 3] << 24 | (uint32_t)buf[i + 2] << 16 |
                  (uint32_t)buf[i + 1] << 8 | (uint32_t)buf[i]))
              : (((uint32_t)buf[i] << 24 | (uint32_t)buf[i + 1] << 16 |
                  (uint32_t)buf[i + 2] << 8 | (uint32_t)buf[i + 3])));
  }
  return out;
}
uint32_t read_u32(const uint8_t *buf, int is_le) {
  return is_le ? (((uint32_t)buf[3] << 24 | (uint32_t)buf[2] << 16 |
                   (uint32_t)buf[1] << 8 | (uint32_t)buf[0]))
               : (((uint32_t)buf[0] << 24 | (uint32_t)buf[1] << 16 |
                   (uint32_t)buf[2] << 8 | (uint32_t)buf[3]));
}
std::vector<double> read_tiff_rat(const uint8_t *buf, int count, int is_le) {
  std::vector<double> out;
  uint32_t a, b;
  for (int i = 0; i < 8 * count; i += 8) {
    a = read_u32(buf + i, is_le);
    b = read_u32(buf + i + 4, is_le);
    out.push_back((double)a / (double)b);
  }
  return out;
}
std::vector<float> read_tiff_float(const uint8_t *buf, int count, int is_le) {
  std::vector<float> out;
  std::vector<uint32_t> raw = read_u32(buf, count, is_le);
  for (int i = 0; i < count; i++) {
    out.push_back(0);
    memcpy(&out.back(), &raw[i], 4);
  }
  return out;
}
std::vector<double> read_tiff_double(const uint8_t *buf, int count, int is_le) {
  std::vector<double> out;
  uint64_t tmp;
  for (int i = 0; i < 8 * count; i += 8) {
    memcpy(&tmp, &buf[i], 8);
    if (!is_le)
      tmp = __builtin_bswap64(tmp);
    out.push_back(0);
    memcpy(&out.back(), &tmp, 8);
  }
  return out;
}

constexpr uint8_t TIFF_SHORT = 3, TIFF_RATIONAL = 5;

enum IfdKind { Ifd0, IfdExif, IfdGps };
struct TiffTag {
  uint16_t id;
  IfdKind tiff_namespace;
  uint32_t unit_size;
  uint8_t dtype;
  uint32_t count;
  std::vector<uint8_t> data; // big-endian
};

std::vector<TiffTag> extract_tiff_tags(uint8_t *buf, uint32_t offset,
                                       size_t size, IfdKind ifd_kind, int is_le,
                                       std::set<uint32_t> &visited) {
  std::vector<TiffTag> tags;

  // the cap also bounds recursion depth - a long chain of distinct IFDs would
  // otherwise still blow the worker's stack
  if (visited.size() >= 32 || !visited.insert(offset).second)
    return tags;

  if ((uint64_t)offset + 2 > size)
    return tags;

  uint16_t n_tags = read_u16(buf + offset, is_le);
  uint64_t ifd_end = (uint64_t)offset + 2 + (uint64_t)n_tags * 12;
  if (ifd_end > size) {
    LOG(PRI_ERR, "ifd at %u overruns exif buffer\n", offset);
    return tags;
  }

  for (int i = 0; i < n_tags; i++) {
    uint8_t *tagbuf = buf + offset + 2 + i * 12;

    uint16_t tag_id = read_u16(tagbuf, is_le);
    uint16_t data_type = read_u16(tagbuf + 2, is_le);
    uint32_t data_count = read_u32(tagbuf + 4, is_le);
    uint32_t data_offset = read_u32(tagbuf + 8, is_le);

    int unit_size;
    switch (data_type) {
    case 1:
    case 2:
    case 6:
    case 7:
      unit_size = 1;
      break;
    case 3:
    case 8:
      unit_size = 2;
      break;
    case 4:
    case 9:
    case 11:
    case 13:
      unit_size = 4;
      break;
    case 5:
    case 10:
    case 12:
      unit_size = 8;
      break;
    default:
      LOG(PRI_ERR, "unknown ifd tag type encountered - %d\n", data_type);
      continue;
    }

    uint64_t data_size = (uint64_t)unit_size * data_count;
    uint8_t *true_data;
    if (data_size <= 4)
      true_data = tagbuf + 8;
    else if ((uint64_t)data_offset + data_size <= size)
      true_data = buf + data_offset;
    else {
      LOG(PRI_ERR, "tag %04x data overruns exif buffer\n", tag_id);
      continue;
    }

    std::vector<uint8_t> tag_data(true_data, true_data + data_size);
    if (unit_size > 1 && is_le) {
      for (size_t j = 0; j + unit_size <= tag_data.size(); j += unit_size) {
        if (data_type == 5 || data_type == 10) {
          std::reverse(tag_data.begin() + j,
                       tag_data.begin() + j + unit_size / 2);
          std::reverse(tag_data.begin() + j + unit_size / 2,
                       tag_data.begin() + j + unit_size);
        } else
          std::reverse(tag_data.begin() + j, tag_data.begin() + j + unit_size);
      }
    }

    auto follow = [&](IfdKind kind) {
      if ((data_type != 4 && data_type != 13) || tag_data.size() < 4)
        return;
      std::vector<TiffTag> sub_tags = extract_tiff_tags(
          buf, read_u32(tag_data.data(), 0), size, kind, is_le, visited);
      tags.insert(tags.end(), sub_tags.begin(), sub_tags.end());
    };
    if (tag_id == 0x014a)
      follow(ifd_kind);
    if (tag_id == 0x8769)
      follow(IfdKind::IfdExif);
    if (tag_id == 0x8825)
      follow(IfdKind::IfdGps);

    tags.push_back({tag_id, ifd_kind, (uint32_t)unit_size, (uint8_t)data_type,
                    data_count, tag_data});
  }

  if (ifd_end + 4 > size)
    return tags;
  uint32_t next_ifd = read_u32(buf + ifd_end, is_le);
  if (next_ifd != 0) {
    std::vector<TiffTag> next_tags =
        extract_tiff_tags(buf, next_ifd, size, IfdKind::Ifd0, is_le, visited);
    tags.insert(tags.end(), next_tags.begin(), next_tags.end());
  }

  return tags;
}

std::string tag_str(const TiffTag &tag) {
  return std::string(tag.data.begin(),
                     std::find(tag.data.begin(), tag.data.end(), 0));
}

std::optional<time_t> parse_exif_time(const TiffTag *tag) {
  if (!tag)
    return std::nullopt;
  std::string s = tag_str(*tag);
  struct tm t = {};
  if (!strptime(s.c_str(), "%Y:%m:%d %H:%M:%S", &t))
    return std::nullopt;
  return timegm(&t);
}

std::optional<long> parse_exif_tz(const TiffTag *tag) {
  if (!tag)
    return std::nullopt;
  std::string s = tag_str(*tag);
  char sgn;
  int hours, mins;
  if (sscanf(s.c_str(), "%c%d:%d", &sgn, &hours, &mins) != 3 ||
      (sgn != '+' && sgn != '-'))
    return std::nullopt;
  return (sgn == '-' ? -1L : 1L) * (hours * 3600L + mins * 60L);
}

std::optional<double> parse_gps_coord(const TiffTag *coord, const TiffTag *ref,
                                      char pos, char neg) {
  if (!coord || !ref || ref->data.empty())
    return std::nullopt;
  int sgn = (ref->data[0] == pos) - (ref->data[0] == neg);
  if (sgn == 0)
    return std::nullopt;
  std::vector<double> dms = read_tiff_rat(coord->data.data(), 3, 0);
  if (!std::all_of(dms.begin(), dms.end(),
                   [](double v) { return std::isfinite(v); }))
    return std::nullopt;
  return sgn * (dms[0] + dms[1] / 60.0 + dms[2] / 3600.0);
}

void populate_meta_tiff(ImageMeta &meta, std::vector<TiffTag> tags) {
  auto tag_for = [&tags](IfdKind kind, uint32_t id) {
    for (int i = 0; i < tags.size(); i++) {
      if (tags[i].tiff_namespace == kind && tags[i].id == id)
        return &(tags[i]);
    }
    return (TiffTag *)nullptr;
  };
  auto typed_tag_for = [&](IfdKind kind, uint32_t id, uint8_t dtype,
                           uint32_t count) {
    TiffTag *tag = tag_for(kind, id);
    return tag && tag->dtype == dtype && tag->count >= count ? tag : nullptr;
  };

  TiffTag *tmp;
  if ((tmp = tag_for(Ifd0, 0x010d))) {
    meta.fieldmask |= META_HAS_DOCNAME;
    meta.document_name = tag_str(*tmp);
  }
  const TiffTag *res_unit = typed_tag_for(Ifd0, 0x0128, TIFF_SHORT, 1);
  const TiffTag *res_x = typed_tag_for(Ifd0, 0x011a, TIFF_RATIONAL, 1);
  const TiffTag *res_y = typed_tag_for(Ifd0, 0x011b, TIFF_RATIONAL, 1);
  if (res_unit && res_x && res_y) {
    meta.res_x_ppi = read_tiff_rat(res_x->data.data(), 1, 0)[0];
    meta.res_y_ppi = read_tiff_rat(res_y->data.data(), 1, 0)[0];
    if (read_u16(res_unit->data.data(), 0) == 3) {
      meta.res_x_ppi /= 2.54;
      meta.res_y_ppi /= 2.54;
    }
    if (std::isfinite(meta.res_x_ppi) && std::isfinite(meta.res_y_ppi))
      meta.fieldmask |= META_HAS_RESOLUTION;
  }
  if ((tmp = tag_for(Ifd0, 0x010f))) {
    meta.fieldmask |= META_HAS_CAMMAKE;
    meta.camera_make = tag_str(*tmp);
  }
  if ((tmp = tag_for(Ifd0, 0x0110))) {
    meta.fieldmask |= META_HAS_CAMMODEL;
    meta.camera_model = tag_str(*tmp);
  }
  if ((tmp = tag_for(IfdExif, 0xa433))) {
    meta.fieldmask |= META_HAS_LENSMAKE;
    meta.lens_make = tag_str(*tmp);
  }
  if ((tmp = tag_for(IfdExif, 0xa434))) {
    meta.fieldmask |= META_HAS_LENSMODEL;
    meta.lens_model = tag_str(*tmp);
  }
  if ((tmp = typed_tag_for(IfdExif, 0xa405, TIFF_SHORT, 1))) {
    meta.fieldmask |= META_HAS_FOCALLENGTH;
    meta.focal_length_35mm = read_u16(tmp->data.data(), 0);
  }
  for (uint16_t id : {0x9003, 0x9004}) {
    std::optional<time_t> t = parse_exif_time(tag_for(IfdExif, id));
    if (!t)
      continue;
    std::optional<long> tz =
        parse_exif_tz(tag_for(IfdExif, 0x9011 + (id - 0x9003)));
    meta.fieldmask |= META_HAS_CREATED | (tz ? META_HAS_CREATED_TZ : 0);
    meta.created_at_tz = tz.value_or(0);
    meta.created_at = *t - meta.created_at_tz;
    break;
  }
  if (std::optional<time_t> t = parse_exif_time(tag_for(Ifd0, 0x0132))) {
    std::optional<long> tz = parse_exif_tz(tag_for(IfdExif, 0x9010));
    meta.fieldmask |= META_HAS_MODIFIED | (tz ? META_HAS_MODIFIED_TZ : 0);
    meta.modified_at_tz = tz.value_or(0);
    meta.modified_at = *t - meta.modified_at_tz;
  }
  if (std::optional<double> lat = parse_gps_coord(
          typed_tag_for(IfdGps, 0x0002, TIFF_RATIONAL, 3),
          tag_for(IfdGps, 0x0001), 'N', 'S')) {
    meta.lat = *lat;
    meta.fieldmask |= META_HAS_LAT;
  }
  if (std::optional<double> lon = parse_gps_coord(
          typed_tag_for(IfdGps, 0x0004, TIFF_RATIONAL, 3),
          tag_for(IfdGps, 0x0003), 'E', 'W')) {
    meta.lon = *lon;
    meta.fieldmask |= META_HAS_LON;
  }
}

std::string latin1_utf8(std::string txt) {
  std::string out;
  for (uint8_t c : txt) {
    if (c < 0x80)
      out.push_back(c);
    else {
      out.push_back(0xc0 | c >> 6);
      out.push_back(0x80 | (c & 0x3f));
    }
  }
  return out;
}

void pull_meta_tiff(ImageMeta &meta, uint8_t *buf, size_t size) {
  if (size < 8)
    return;
  int is_le = 0;
  if (buf[0] == 0x49)
    is_le = 1;
  if ((is_le && memcmp(buf, "\x49\x49\x2a\x00", 4)) ||
      (!is_le && memcmp(buf, "\x4d\x4d\x00\x2a", 4))) {
    LOG(PRI_ERR, "Invalid byte order encountered while parsing TIFF\n");
    return;
  }

  uint32_t ifd0 = read_u32(buf + 4, is_le);
  std::set<uint32_t> visited;
  std::vector tags = extract_tiff_tags(buf, ifd0, size, Ifd0, is_le, visited);

  populate_meta_tiff(meta, tags);
}

void pull_meta_png(ImageMeta &meta, uint8_t *buf, size_t size) {
  if (size <= 24 || memcmp((const uint8_t *)buf,
                           (const uint8_t *)"\x89PNG\x0D\x0A\x1A\x0A", 8))
    return;

  uint8_t *buf_ptr = buf + 8;
  while ((buf_ptr - buf + 12 < size) && memcmp(buf_ptr + 4, "IEND", 4)) {
    uint32_t chunk_size = read_u32(buf_ptr, 0);
    if (chunk_size > (size - (buf_ptr - buf) - 12))
      break;

    uint8_t *chunk_id = buf_ptr + 4;

    if (!memcmp(chunk_id, "eXIf", 4)) {
      do {
        uint8_t *exif_ptr = buf_ptr + 4;
        uint32_t exif_size = read_u32(exif_ptr - 4, 0);

        if ((size_t)((exif_ptr + 4 - buf) + exif_size) > size) {
          LOG(PRI_ERR,
              "Exif buffer would overflow image (exif size %u, remaining "
              "%zu)\n",
              exif_size, (size_t)(size - (exif_ptr + 4 - buf)));
          break;
        }
        if (exif_size < 8)
          break;
        int is_le = 0;
        if (exif_ptr[4] == 0x49)
          is_le = 1;
        if ((is_le && memcmp(exif_ptr + 4, "\x49\x49\x2a\x00", 4)) ||
            (!is_le && memcmp(exif_ptr + 4, "\x4d\x4d\x00\x2a", 4))) {
          LOG(PRI_ERR,
              "Invalid byte order encountered while parsing PNG exif\n");
          break;
        }

        uint32_t ifd0 = read_u32(exif_ptr + 8, is_le);
        std::set<uint32_t> visited;
        std::vector tags = extract_tiff_tags(exif_ptr + 4, ifd0, exif_size,
                                             Ifd0, is_le, visited);

        populate_meta_tiff(meta, tags);
      } while (0);
    }

    if (!memcmp(chunk_id, "tEXt", 4) || !memcmp(chunk_id, "iTXt", 4)) {
      uint needs_latin1_decode = !memcmp(chunk_id, "tEXt", 4);
      uint8_t *sep_off = (uint8_t *)memchr(buf_ptr + 8, 0, chunk_size);
      if (sep_off == nullptr)
        sep_off = buf_ptr + 8 + chunk_size; // <msg>:"" fallback

      const char *data = (const char *)buf_ptr + 8;
      const char *end = data + chunk_size;
      const char *sep = (const char *)memchr(data, 0, chunk_size);
      if (sep != data) {
        std::string key(data, sep ? sep : end);
        std::string val(sep ? sep + 1 : end, end);
        if (needs_latin1_decode) {
          key = latin1_utf8(key);
          val = latin1_utf8(val);
        }
        meta.comments.push_back(std::pair(key, val));
      }
    }

    if (!memcmp(chunk_id, "zTXt", 4)) {
      // todo: decompress
      const char *data = (const char *)buf_ptr + 8;
      const char *sep = (const char *)memchr(data, 0, chunk_size);
      char val[256] = {0};
      if (sep && (sep + 1 < data + chunk_size)) {
        std::string key(data, sep);
        snprintf(val, 256, "<%u byte compressed block (method %u)>", chunk_size,
                 sep[1]);
        meta.comments.push_back(std::pair(key, val));
      }
    }

    buf_ptr += 12 + chunk_size;
  }
}

void pull_meta_jpg(ImageMeta &meta, uint8_t *buf, size_t size) {
  if (size <= 2 || memcmp(buf, "\xff\xd8", 2))
    return;

  size_t off = 2;
  while (off + 4 <= size) {
    uint16_t seg_id = read_u16(buf + off, 0);
    uint16_t seg_length = read_u16(buf + off + 2, 0);
    if ((seg_id >> 8) != 0xff || seg_id == 0xffd9 || seg_id == 0xffda ||
        seg_length < 2 || off + 2 + seg_length > size)
      break;

    if (seg_id == 0xffe1 && seg_length >= 16 &&
        !memcmp(buf + off + 4, "Exif\x00\x00", 6)) {
      do {
        uint8_t *exif_ptr = buf + off + 10;
        int is_le = exif_ptr[0] == 0x49;
        if ((is_le && memcmp(exif_ptr, "\x49\x49\x2a\x00", 4)) ||
            (!is_le && memcmp(exif_ptr, "\x4d\x4d\x00\x2a", 4))) {
          LOG(PRI_ERR,
              "Invalid byte order encountered while parsing JPG exif\n");
          break;
        }

        uint32_t ifd0 = read_u32(exif_ptr + 4, is_le);
        std::set<uint32_t> visited;
        std::vector tags = extract_tiff_tags(exif_ptr, ifd0, seg_length - 8,
                                             Ifd0, is_le, visited);

        populate_meta_tiff(meta, tags);
      } while (0);
    }

    off += 2 + seg_length;
  }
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
      // mupdf's numbering, not EXIF's: 1-4 ccw quarter turns, 5-8 the
      // same after a horizontal flip.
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

  switch (meta.format) {
  case FORMAT_PNG:
    pull_meta_png(meta, data.data(), data.size());
    break;

  case FORMAT_JPEG:
    pull_meta_jpg(meta, data.data(), data.size());
    break;

  case FORMAT_TIFF:
    pull_meta_tiff(meta, data.data(), data.size());
    break;

  case FORMAT_GIF:
  case FORMAT_BMP:
  case FORMAT_PNM:
    // todo: implement
    break;

  case FORMAT_PSD:
  case FORMAT_JPX:
  case FORMAT_JBIG2:
  case FORMAT_AVIF:
  case FORMAT_WEBP:
  case FORMAT_JXL_NAKED:
  case FORMAT_JXL:
  case FORMAT_UNKNOWN:
    // unsupported formats
    break;
  }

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
    const size_t end = std::min<size_t>(read_u32(buf, 0), n);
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
