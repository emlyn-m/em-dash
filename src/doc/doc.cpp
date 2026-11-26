#include "doc/doc.hpp"

#include "doc/backend.hpp"
#include "log.hpp"

#include <strings.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ui {

namespace {

struct Ext {
  const char *ext;
  DocKind kind;
};

constexpr Ext EXTS[] = {
    {".pdf", DOC_PAGED}, {".epub", DOC_PAGED}, {".cbz", DOC_PAGED},
    {".xps", DOC_PAGED}, {".fb2", DOC_PAGED},  {".txt", DOC_TEXT},
    {".md", DOC_TEXT},   {".log", DOC_TEXT},   {".png", DOC_IMAGE},
};

Doc g_doc;
std::function<void()> g_on_update;
unsigned g_gen = 0;

doc_detail::Backend *backend_for(DocKind kind) {
  switch (kind) {
  case DOC_PAGED:
    return &doc_detail::mupdf_backend();
  case DOC_TEXT:
    return &doc_detail::text_backend();
  case DOC_IMAGE:
    return &doc_detail::image_backend();
  default:
    return nullptr;
  }
}

DocKind sniff(const std::string &path) {
  unsigned char buf[512];
  FILE *f = fopen(path.c_str(), "rb");
  if (!f)
    return DOC_NONE;
  size_t n = fread(buf, 1, sizeof buf, f);
  fclose(f);

  auto starts = [&](const char *magic, size_t len) {
    return n >= len && !memcmp(buf, magic, len);
  };
  // PK covers epub/cbz - mupdf tells them apart by content.
  if (starts("%PDF", 4) || starts("PK\3\4", 4))
    return DOC_PAGED;
  if (starts("\x89PNG\r\n\x1a\n", 8))
    return DOC_IMAGE;
  if (n > 0 && !memchr(buf, 0, n))
    return DOC_TEXT;
  return DOC_NONE;
}

void request(bool reopen) {
  g_doc.loading = true;
  backend_for(g_doc.kind)->request(++g_gen, g_doc.path, g_doc.page, reopen);
  doc_detail::notify();
}

} // namespace

namespace doc_detail {

void finish(unsigned gen, int page_count, bool ok,
            const std::function<void()> &apply) {
  if (gen != g_gen)
    return;
  if (apply)
    apply();
  g_doc.page_count = page_count;
  g_doc.loading = false;
  g_doc.failed = !ok;
  notify();
}

Doc &state() { return g_doc; }

void notify() {
  if (g_on_update)
    g_on_update();
}

} // namespace doc_detail

DocKind doc_kind_for(const std::string &path) {
  for (const Ext &e : EXTS) {
    size_t n = strlen(e.ext);
    if (path.size() > n && !strcasecmp(path.c_str() + path.size() - n, e.ext))
      return e.kind;
  }
  return sniff(path);
}

void doc_start(int w, int h, std::function<void()> on_update) {
  g_on_update = std::move(on_update);
  for (int k = 0; k < N_DOC_KINDS; k++)
    backend_for(static_cast<DocKind>(k))->start(w, h);
}

bool doc_open(const std::string &path) {
  DocKind kind = doc_kind_for(path);
  if (kind == DOC_NONE) {
    LOG(PRI_WRN, "doc: no backend for %s\n", path.c_str());
    return false;
  }
  if (g_doc.kind != DOC_NONE && g_doc.kind != kind)
    backend_for(g_doc.kind)->close();

  g_doc.path = path;
  g_doc.kind = kind;
  g_doc.page = 0;
  g_doc.page_count = 0;
  g_doc.failed = false;
  request(true);
  return true;
}

void doc_goto(int page) {
  if (g_doc.page_count <= 0)
    return;
  page = std::clamp(page, 0, g_doc.page_count - 1);
  if (page == g_doc.page)
    return;
  g_doc.page = page;
  request(false);
}

const Doc &doc_state() { return g_doc; }

} // namespace ui
