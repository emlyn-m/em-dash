#include "doc/doc.hpp"

#include "doc/backend.hpp"
#include "doc/image.hpp"
#include "doc/text.hpp"
#include "log.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ui {

namespace {

Doc g_doc;

std::string g_path;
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

DocKind sniff(FILE *f) {
  unsigned char buf[512];
  size_t n = fread(buf, 1, sizeof buf, f);

  auto starts = [&](const char *magic, size_t len) {
    return n >= len && !memcmp(buf, magic, len);
  };
  // PK covers epub/cbz - mupdf tells them apart by content.
  if (starts("%PDF", 4) || starts("PK\3\4", 4))
    return DOC_PAGED;
  // fb2 is xml, so it'd otherwise pass as text.
  if (memmem(buf, n, "<FictionBook", 12))
    return DOC_PAGED;

  if (ImageFormat fmt = detect_format(buf, n); fmt != FORMAT_UNKNOWN) {
    g_doc.unsupported = !can_decode(fmt);
    return DOC_IMAGE;
  }

  if (n > 0 &&
      detect_enc(std::string((char *)buf, n)) != TextEncoding::ENC_UNKNOWN)
    return DOC_TEXT;

  return DOC_NONE;
}

void request(bool reopen) {
  g_doc.rendering = true;
  backend_for(g_doc.kind)->request(++g_gen, g_path, g_doc.page, reopen);
  doc_detail::notify();
}

} // namespace

namespace doc_detail {

void finish(unsigned gen, int page_count, void *metadata, bool ok,
            const std::function<void()> &apply) {
  if (gen != g_gen)
    return;
  if (apply)
    apply();

  g_doc.metadata = metadata;
  g_doc.page_count = page_count;
  g_doc.rendering = false;
  g_doc.failed = !ok;

  notify();
}

Doc &state() { return g_doc; }

void notify() {
  if (g_on_update)
    g_on_update();
}

} // namespace doc_detail

void doc_start(int w, int h, std::function<void()> on_update) {
  g_on_update = std::move(on_update);
  for (int k = 0; k < N_DOC_KINDS; k++)
    backend_for(static_cast<DocKind>(k))->start(w, h);
}

bool doc_open(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    LOG(PRI_WRN, "doc: can't open %s\n", path.c_str());
    return false;
  }
  g_path = path;
  g_doc.page = 0;
  g_doc.unsupported = false;
  g_doc.failed = false;
  g_doc.scroll = 0;
  g_doc.page_count = 0;
  g_doc.metadata = nullptr;

  const DocKind prev = g_doc.kind, kind = sniff(f);
  g_doc.kind = kind;

  fclose(f);
  if (prev != DOC_NONE && prev != kind)
    backend_for(prev)->close();
  if (kind == DOC_NONE) {
    LOG(PRI_WRN, "doc: no backend for %s\n", path.c_str());
    ++g_gen;
    g_path.clear();
    Doc reset;
    reset.fetching = g_doc.fetching;
    reset.fetch_failed = g_doc.fetch_failed;
    reset.unsupported = true;
    g_doc = reset;
    doc_detail::notify();
    return false;
  }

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
  g_doc.scroll = 0;
  request(false);
}

void doc_scroll(int dy) {
  if (g_doc.page_count <= 0)
    return;
  const int page = g_doc.page;
  backend_for(g_doc.kind)->scroll(g_doc, dy);
  if (g_doc.page != page)
    request(false);
  else
    doc_detail::notify();
}

const Doc &doc_state() { return g_doc; }

} // namespace ui
