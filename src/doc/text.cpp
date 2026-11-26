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
      doc_detail::finish(gen, 1, true, nullptr);
      return;
    }
    g_body.clear();
    std::thread([gen, path] {
      std::string body;
      bool ok = read_file(path, body);
      post_to_main([gen, ok, body = std::move(body)] {
        doc_detail::finish(gen, 1, ok, [&] { g_body = body; });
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
