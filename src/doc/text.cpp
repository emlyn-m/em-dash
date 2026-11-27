#include "doc/text.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <glib.h>

#include <cstdio>
#include <thread>

namespace ui {

namespace {

constexpr size_t MAX_BYTES = 1 << 20;

std::string g_body;
TextMeta g_metadata;

TextEncoding find_enc(std::string body) {
  uint8_t *body_c = (uint8_t *)body.c_str();
  if (body.length() >= 3 && body_c[0] == 0xef && body_c[1] == 0xbb &&
      body_c[2] == 0xbf) {
    return TextEncoding::ENC_UTF8;
  } else if (body.length() >= 2 && body_c[0] == 0xff && body_c[0] == 0xfe) {
    return TextEncoding::ENC_UTF16_LE_BOM;
  } else if (body.length() >= 2 && body_c[0] == 0xfe && body_c[1] == 0xff) {
    return TextEncoding::ENC_UTF16_BE_BOM;
  }

  int extra_bytes;
  bool ascii = true;
  for (int i = 0; i < body.length(); i++) {
    if (body_c[i] <= 0x7f) {
      i++;
      continue;
    }

    ascii = false;
    if ((body_c[i] & 0xe0) == 0xc0)
      extra_bytes = 1;
    else if ((body_c[i] & 0xf0) == 0xe0)
      extra_bytes = 2;
    else if ((body_c[i] & 0xf8) == 0xf0)
      extra_bytes = 3;
    else
      return TextEncoding::ENC_UNKNOWN;

    if (i + extra_bytes >= body.length())
      return ENC_UNKNOWN;

    for (int j = 1; j <= extra_bytes; j++) {
      if ((body_c[i + j] & 0xC0) != 0x80) {
        return ENC_UNKNOWN;
      }
    }
    i += extra_bytes + 1;
  }

  return ascii ? ENC_ASCII : ENC_UTF8;
}

void populate_metadata(std::string body) {
  g_metadata.enc = find_enc(body);
  g_metadata.length = body.length();
}

bool read_file(const std::string &path, std::string &out) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    LOG(PRI_ERR, "text: can't open %s\n", path.c_str());
    return false;
  }
  out.resize(MAX_BYTES);
  out.resize(fread(&out[0], 1, MAX_BYTES, f));
  fclose(f);
  // MAX_BYTES can split a codepoint, and pango drops the whole layout on
  // invalid utf-8.
  const gchar *end;
  if (!g_utf8_validate(out.data(), out.size(), &end))
    out.resize(end - out.data());
  return true;
}

struct TextBackend : doc_detail::Backend {
  void start(int, int) override {}

  void request(unsigned gen, const std::string &path, int,
               bool reopen) override {
    if (!reopen) {
      doc_detail::finish(gen, 1, nullptr, true, nullptr);
      return;
    }
    g_body.clear();
    std::thread([gen, path] {
      std::string body;
      bool ok = read_file(path, body);
      populate_metadata(body);
      post_to_main([gen, ok, body = std::move(body)] {
        doc_detail::finish(gen, 1, &g_metadata, ok, [&] { g_body = body; });
      });
    }).detach();
  }

  void close() override { g_body.clear(); }
};

} // namespace

namespace doc_detail {
Backend &text_backend() {
  static TextBackend b;
  return b;
}
} // namespace doc_detail

const std::string &text_body() { return g_body; }

} // namespace ui
