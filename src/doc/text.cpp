#include "doc/text.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"
#include "theme.hpp"

#include <endian.h>
#include <glib.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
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
  size_t size = data.size();
  char *buf = (char *)data.data();

  int big_endian;
  if (enc == ENC_UTF16_LE_BOM)
    return;
  if (enc == ENC_UTF16_BE_BOM)
    big_endian = 1;
  if (enc == ENC_UTF16) {
    int null_parity[2] = {0, 0};
    for (int i = 0; i < size; i++)
      null_parity[i % 2] += (buf[i] == 0);
    big_endian = null_parity[0] > null_parity[1];
  }

  if (big_endian) {
    uint8_t tmp;
    for (int i = 0; i < size; i += 2) {
      tmp = buf[i];
      buf[i] = buf[i + 1];
      buf[i + 1] = tmp;
    }
  }
}

void utf16_to_utf8(std::string &data) {
  const char *data_c = data.c_str();
  size_t size = data.size();
  ssize_t size16 = size / 2;
  gunichar2 buf16[size16];
  memcpy(buf16, data_c, size);
  GError *error = NULL;
  char *buf8 = g_utf16_to_utf8(buf16, size16, NULL, NULL, &error);
  if (buf8 == NULL) {
    LOG(PRI_ERR, "failed to convert utf16->utf8: %s\n", error->message);
    return;
  }
  int utf8_len = strlen(buf8);
  char *utf8_out = data.data();
  for (int i = 0; i < utf8_len; i++) {
    utf8_out[i] = buf8[i];
  }
  data.resize(utf8_len);
}

unsigned long char_length(std::string body, TextEncoding enc) {
  if (enc == TextEncoding::ENC_UNKNOWN || enc == TextEncoding::ENC_ASCII) {
    return body.length();
  }
  const unsigned char *buf = (const unsigned char *)body.c_str();

  unsigned long l = 0;
  for (int i = 0; i < body.size(); i++) {
    if ((buf[i] & 0xfc) == 0xdc)
      continue; // skip low surrogates
    if ((buf[i] & 0xc0) == 0x80)
      continue; // skip continuation bytes

    l++;
  }

  return l;
}

void populate_metadata(std::string body, TextEncoding enc) {
  g_metadata.enc = enc;
  g_metadata.length = body.length();
  g_metadata.true_length = char_length(body, g_metadata.enc);
}

bool read_file(const std::string &path, std::string &out, TextEncoding *enc) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    LOG(PRI_ERR, "text: can't open %s\n", path.c_str());
    return false;
  }
  out.resize(MAX_BYTES);
  out.resize(fread(&out[0], 1, MAX_BYTES, f));
  fclose(f);

  *enc = detect_enc(out);
  if (*enc == ENC_ASCII) {
    return true;
  }

  const gchar *end;
  if (*enc == ENC_UTF16_BE_BOM || *enc == ENC_UTF16 ||
      *enc == ENC_UTF16_LE_BOM) {
    utf16_ensure_le(out, *enc);
    for (int i = 0; i < 10; i++) {
      printf("%04hx ", (out.c_str())[i]);
    }
    printf("\n");
    utf16_to_utf8(out);
  }
  int utf8_valid = g_utf8_validate(out.data(), out.size(), &end);
  if (end - out.data() == 0) {
    *enc = ENC_UTF16;
    utf16_to_utf8(out);
    utf8_valid = g_utf8_validate(out.data(), out.size(), &end);
  }
  if (!utf8_valid) {
    out.resize(end - out.data());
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
      TextEncoding original_enc;
      bool ok = read_file(path, body, &original_enc);
      populate_metadata(body, original_enc);
      auto wrapped = wrap(body, cols);
      post_to_main([gen, ok, wrapped = std::move(wrapped)]() mutable {
        doc_detail::finish(gen, wrapped.line_starts.size(), &g_metadata, ok,
                           [&] { g_wrapped = std::move(wrapped); });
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

TextEncoding detect_enc(std::string body) {
  uint8_t *body_c = (uint8_t *)body.c_str();

  if (body.length() >= 3 && body_c[0] == 0xef && body_c[1] == 0xbb &&
      body_c[2] == 0xbf) {
    return TextEncoding::ENC_UTF8_BOM;
  } else if (body.length() >= 2 && body_c[0] == 0xff && body_c[1] == 0xfe) {
    return TextEncoding::ENC_UTF16_LE_BOM;
  } else if (body.length() >= 2 && body_c[0] == 0xfe && body_c[1] == 0xff) {
    return TextEncoding::ENC_UTF16_BE_BOM;
  }

  int extra_bytes;
  bool ascii = true;
  for (int i = 0; i < body.length(); i++) {
    if (body_c[i] <= 0x7f) {
      continue;
    }

    ascii = false;
    if ((body_c[i] & 0xe0) == 0xc0)
      extra_bytes = 1;
    else if ((body_c[i] & 0xf0) == 0xe0)
      extra_bytes = 2;
    else if ((body_c[i] & 0xf8) == 0xf0)
      extra_bytes = 3;
    else {
      return TextEncoding::ENC_UNKNOWN;
    }

    if (i + extra_bytes >= body.length()) {
      break; // may be called on a clipped segment
    }

    for (int j = 1; j <= extra_bytes; j++) {
      if ((body_c[i + j] & 0xC0) != 0x80) {
        return ENC_UNKNOWN;
      }
    }
    i += extra_bytes;
  }

  return ascii ? ENC_ASCII : ENC_UTF8;
}

} // namespace ui
