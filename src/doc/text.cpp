#include "doc/text.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"
#include "theme.hpp"

#include <glib.h>
#include <pango/pangocairo.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

namespace ui {

namespace {

constexpr size_t MAX_BYTES = 1 << 20;
constexpr int TAB_STOP = 8;

struct Wrapped {
  std::string text;
  std::vector<uint32_t> line_starts;
};

Wrapped g_wrapped;
int g_cols = 1, g_rows = 1;
double g_line_px = 1;
TextMeta g_metadata;

void utf16_ensure_le(std::string &data, TextEncoding enc) {
  const size_t size = data.size();
  char *buf = data.data();

  bool big_endian = enc == ENC_UTF16_BE_BOM;
  if (enc == ENC_UTF16) {
    size_t null_parity[2] = {0, 0};
    for (size_t i = 0; i < size; i++)
      null_parity[i % 2] += (buf[i] == 0);
    big_endian = null_parity[0] > null_parity[1];
  }

  if (big_endian)
    for (size_t i = 0; i + 1 < size; i += 2)
      std::swap(buf[i], buf[i + 1]);
}

bool utf16_to_utf8(std::string &data, bool &truncated) {
  const auto *src = reinterpret_cast<const gunichar2 *>(data.data());
  glong read = 0, written = 0;
  GError *error = nullptr;
  gchar *buf8 = g_utf16_to_utf8(src, data.size() / 2, &read, &written, &error);
  // Keep everything before the first invalid unit
  if (!buf8 && read > 0) {
    g_clear_error(&error);
    buf8 = g_utf16_to_utf8(src, read, nullptr, &written, &error);
  }
  if (!buf8) {
    LOG(PRI_ERR, "failed to convert utf16->utf8: %s\n", error->message);
    g_error_free(error);
    return false;
  }
  truncated |= static_cast<size_t>(read) < data.size() / 2;
  data.assign(buf8, written);
  g_free(buf8);
  return true;
}

unsigned long char_length(const std::string &body) {
  unsigned long l = 0;
  for (unsigned char c : body)
    l += (c & 0xc0) != 0x80;
  return l;
}

std::string cp1252_to_utf8(const std::string &body) {
  constexpr gunichar BAD = 0xfffd;
  constexpr gunichar HIGH[32] = {
      0x20ac, BAD,    0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
      0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, BAD,    0x017d, BAD,
      BAD,    0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
      0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, BAD,    0x017e, 0x0178};
  std::string out;
  out.reserve(body.size() + body.size() / 8);
  for (unsigned char c : body) {
    char utf8[6];
    out.append(utf8, g_unichar_to_utf8(
                         c >= 0x80 && c <= 0x9f ? HIGH[c - 0x80] : c, utf8));
  }
  return out;
}

bool read_file(const std::string &path, std::string &out, TextMeta &meta) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    LOG(PRI_ERR, "text: can't open %s\n", path.c_str());
    return false;
  }
  out.resize(MAX_BYTES);
  out.resize(fread(&out[0], 1, MAX_BYTES, f));
  struct stat st;
  meta.size_bytes = fstat(fileno(f), &st) ? out.size() : st.st_size;
  meta.truncated = meta.size_bytes > out.size();
  fclose(f);

  meta.enc = detect_enc(out);
  if (meta.enc == ENC_UTF16_BE_BOM || meta.enc == ENC_UTF16 ||
      meta.enc == ENC_UTF16_LE_BOM) {
    utf16_ensure_le(out, meta.enc);
    return utf16_to_utf8(out, meta.truncated);
  }

  // g_utf8_validate rejects NULs
  std::replace(out.begin(), out.end(), '\0', ' ');
  const gchar *end;
  if (g_utf8_validate(out.data(), out.size(), &end))
    return true;

  const size_t valid = end - out.data();
  const bool clipped =
      meta.truncated && g_utf8_get_char_validated(end, out.size() - valid) ==
                            static_cast<gunichar>(-2);
  if (clipped) {
    out.resize(valid);
  } else {
    out = cp1252_to_utf8(out);
    meta.enc = ENC_CP1252;
  }
  return true;
}

// Assumes FONT_FAMILY is monospace.
void measure_grid(int w, int h) {
  cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1, 1);
  cairo_t *cr = cairo_create(surf);
  PangoLayout *layout = pango_cairo_create_layout(cr);
  PangoFontDescription *desc = pango_font_description_new();
  pango_font_description_set_family(desc, FONT_FAMILY);
  pango_font_description_set_absolute_size(desc, TEXT_PX * PANGO_SCALE);
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  PangoRectangle one, two;
  pango_layout_set_text(layout, "MMMMMMMMMM", -1);
  pango_layout_get_extents(layout, nullptr, &one);
  pango_layout_set_text(layout, "M\nM", -1);
  pango_layout_get_extents(layout, nullptr, &two);
  g_object_unref(layout);
  cairo_destroy(cr);
  cairo_surface_destroy(surf);

  const double cell_w = one.width / 10.0;
  const double line_h = two.height - one.height;
  g_line_px = std::max(1.0, line_h / PANGO_SCALE);
  g_cols = std::max(1, int((w - 2 * TEXT_PAD) * PANGO_SCALE / cell_w));
  g_rows = std::max(1, int((h - 2 * TEXT_PAD) * PANGO_SCALE / line_h));
}

int cell_width(gunichar c) {
  return g_unichar_iszerowidth(c) ? 0 : g_unichar_iswide(c) ? 2 : 1;
}

Wrapped wrap(const std::string &body, int cols) {
  constexpr size_t NONE = std::string::npos;
  Wrapped r;
  std::string &out = r.text;
  out.reserve(body.size());
  r.line_starts.push_back(0);

  int col = 0, brk_col = 0;
  size_t brk = NONE;
  bool brk_space = false;

  auto newline = [&] {
    out += '\n';
    r.line_starts.push_back(out.size());
    col = 0;
    brk = NONE;
  };
  auto put = [&](const char *c, size_t len, int w) {
    const bool space = *c == ' ';
    if (col > 0 && col + w > cols) {
      if (space)
        return newline();
      if (brk != NONE) {
        if (brk_space)
          out[brk] = '\n';
        else
          out.insert(brk, 1, '\n');
        r.line_starts.push_back(brk + 1);
        col -= brk_col;
        brk = NONE;
      }
      if (col > 0 && col + w > cols)
        newline();
    }
    out.append(c, len);
    col += w;
    if (space || *c == '-' || w == 2) {
      brk = space ? out.size() - 1 : out.size();
      brk_space = space;
      brk_col = col;
    }
  };

  for (const char *p = body.data(), *end = p + body.size(); p < end;) {
    const char *next = g_utf8_next_char(p);
    if (*p == '\n')
      newline();
    else if (*p == '\t')
      do
        put(" ", 1, 1);
      while (col % TAB_STOP);
    else if (*p != '\r')
      put(p, next - p, cell_width(g_utf8_get_char(p)));
    p = next;
  }
  if (r.line_starts.size() > 1 && r.line_starts.back() == out.size())
    r.line_starts.pop_back();
  return r;
}

int max_top() {
  return std::max(0, int(g_wrapped.line_starts.size()) - g_rows);
}

struct TextBackend : doc_detail::Backend {
  void start(int w, int h) override { measure_grid(w, h); }

  void request(unsigned gen, const std::string &path, int,
               bool reopen) override {
    if (!reopen) {
      doc_detail::finish(gen, g_wrapped.line_starts.size(), &g_metadata, true,
                         nullptr);
      return;
    }
    g_wrapped = {};
    std::thread([gen, path, cols = g_cols] {
      std::string body;
      TextMeta meta;
      bool ok = read_file(path, body, meta);
      meta.true_length = char_length(body);
      auto wrapped = wrap(body, cols);
      post_to_main([gen, ok, meta, wrapped = std::move(wrapped)]() mutable {
        doc_detail::finish(gen, wrapped.line_starts.size(), &g_metadata, ok,
                           [&] {
                             g_wrapped = std::move(wrapped);
                             g_metadata = meta;
                           });
      });
    }).detach();
  }

  void close() override { g_wrapped = {}; }

  void scroll(Doc &d, int dy) override {
    const int lines = static_cast<int>(std::lround(dy / g_line_px));
    d.page = std::clamp(d.page + lines, 0, max_top());
  }
};

} // namespace

namespace doc_detail {
Backend &text_backend() {
  static TextBackend b;
  return b;
}
} // namespace doc_detail

std::string_view text_window() {
  const auto &[text, starts] = g_wrapped;
  const size_t top = doc_state().page;
  if (top >= starts.size())
    return {};
  const size_t bottom = top + g_rows;
  const size_t end = bottom < starts.size() ? starts[bottom] - 1 : text.size();
  return std::string_view(text).substr(starts[top], end - starts[top]);
}

TextEncoding detect_enc(const std::string &body) {
  const auto *body_c = reinterpret_cast<const uint8_t *>(body.data());
  const size_t len = body.length();

  if (len >= 3 && body_c[0] == 0xef && body_c[1] == 0xbb && body_c[2] == 0xbf)
    return ENC_UTF8_BOM;
  if (len >= 2 && body_c[0] == 0xff && body_c[1] == 0xfe)
    return ENC_UTF16_LE_BOM;
  if (len >= 2 && body_c[0] == 0xfe && body_c[1] == 0xff)
    return ENC_UTF16_BE_BOM;

  // NULs never appear in UTF-8 text. BOM-less UTF-16 is mostly-ASCII in
  // practice, so its NULs pile up on one byte parity; binaries scatter them.
  size_t nulls[2] = {0, 0};
  for (size_t i = 0; i < len; i++)
    nulls[i % 2] += body_c[i] == 0;
  const size_t hi = std::max(nulls[0], nulls[1]),
               lo = std::min(nulls[0], nulls[1]);
  if (hi > 0)
    return hi * 16 >= len && lo * 8 <= hi ? ENC_UTF16 : ENC_UNKNOWN;

  bool ascii = true;
  for (size_t i = 0; i < len; i++) {
    if (body_c[i] <= 0x7f)
      continue;

    ascii = false;
    size_t extra_bytes;
    if ((body_c[i] & 0xe0) == 0xc0)
      extra_bytes = 1;
    else if ((body_c[i] & 0xf0) == 0xe0)
      extra_bytes = 2;
    else if ((body_c[i] & 0xf8) == 0xf0)
      extra_bytes = 3;
    else
      return ENC_UNKNOWN;

    if (i + extra_bytes >= len)
      break; // may be called on a clipped segment

    for (size_t j = 1; j <= extra_bytes; j++)
      if ((body_c[i + j] & 0xc0) != 0x80)
        return ENC_UNKNOWN;
    i += extra_bytes;
  }

  return ascii ? ENC_ASCII : ENC_UTF8;
}

} // namespace ui
