#include "doc/mupdf.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <ctime>
#include <mupdf/fitz.h>

#include <algorithm>
#include <climits>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace ui {

namespace {

constexpr float REFLOW_EM = 24;
constexpr int META_BUFSIZE = 256;

struct Request {
  unsigned gen;
  std::string path;
  int page;
  bool reopen;
};

Strip g_strip;
MupdfMeta g_metadata;
int g_w = 0, g_h = 0;

// Leaked on purpose: the detached worker is still waiting at exit(), and
// destroying a condvar with waiters can block forever in glibc.
std::mutex &g_mu = *new std::mutex;
std::condition_variable &g_cv = *new std::condition_variable;
Request g_req;
bool g_pending = false;

// fz_try is setjmp/longjmp: nothing with a destructor may begin its lifetime
// inside one, and returning from inside fz_try corrupts mupdf's error stack.
fz_document *open_doc(fz_context *ctx, const char *path, int *count) {
  char meta_buf_format[META_BUFSIZE] = {0};
  char meta_buf_title[META_BUFSIZE] = {0};
  char meta_buf_author[META_BUFSIZE] = {0};
  char meta_buf_subject[META_BUFSIZE] = {0};
  char meta_buf_keywords[META_BUFSIZE] = {0};
  char meta_buf_creator[META_BUFSIZE] = {0};
  char meta_buf_producer[META_BUFSIZE] = {0};
  char meta_buf_created_at[META_BUFSIZE] = {0};
  char meta_buf_modified_at[META_BUFSIZE] = {0};

  fz_document *doc = nullptr;
  fz_var(doc);
  fz_try(ctx) {
    doc = fz_open_document(ctx, path);
    if (fz_is_document_reflowable(ctx, doc))
      fz_layout_document(ctx, doc, g_w, g_h, REFLOW_EM);
    *count = fz_count_pages(ctx, doc);

    fz_lookup_metadata(ctx, doc, "format", meta_buf_format, META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Title", meta_buf_title, META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Author", meta_buf_author, META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Subject", meta_buf_subject,
                       META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Keywords", meta_buf_keywords,
                       META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Creator", meta_buf_creator,
                       META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:Producer", meta_buf_producer,
                       META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:CreationDate", meta_buf_created_at,
                       META_BUFSIZE);
    fz_lookup_metadata(ctx, doc, "info:ModDate", meta_buf_modified_at,
                       META_BUFSIZE);
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "mupdf: open %s: %s\n", path, fz_caught_message(ctx));
    fz_drop_document(ctx, doc);
    return nullptr;
  }

  g_metadata.format.assign(meta_buf_format, META_BUFSIZE);
  g_metadata.document_title.assign(meta_buf_title, META_BUFSIZE);
  g_metadata.author.assign(meta_buf_author, META_BUFSIZE);
  g_metadata.subject.assign(meta_buf_subject, META_BUFSIZE);
  g_metadata.keywords.assign(meta_buf_keywords, META_BUFSIZE);
  g_metadata.creator.assign(meta_buf_creator, META_BUFSIZE);
  g_metadata.producer.assign(meta_buf_producer, META_BUFSIZE);

  struct tm t_created, t_modified;
  char created_8601[128] = {0}, *cursor_created_old = meta_buf_created_at;
  char modified_8601[128] = {0}, *cursor_modified_old = meta_buf_modified_at;
  int w_created = 0, w_modified = 0;

  while (*(cursor_created_old++) != 0 && *(cursor_modified_old++) != 0) {
    if (*cursor_created_old != 'D' && *cursor_created_old != ':' &&
        *cursor_created_old != '\'')
      created_8601[w_created++] = *cursor_created_old;
    if (*cursor_modified_old != 'D' && *cursor_modified_old != ':' &&
        *cursor_modified_old != '\'')
      modified_8601[w_modified++] = *cursor_modified_old;
  }

  strptime(created_8601, "%Y%m%d%H%M%S%z", &t_created);
  strptime(modified_8601, "%Y%m%d%H%M%S%z", &t_modified);
  g_metadata.created_at = timegm(&t_created);
  g_metadata.modified_at = timegm(&t_modified);

  return doc;
}

bool render_page(fz_context *ctx, fz_document *doc, int n, Raster &out) {
  fz_page *page = nullptr;
  fz_rect bounds;
  fz_var(page);
  fz_try(ctx) {
    page = fz_load_page(ctx, doc, n);
    bounds = fz_bound_page(ctx, page);
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "mupdf: load page %d: %s\n", n, fz_caught_message(ctx));
    fz_drop_page(ctx, page);
    return false;
  }

  float s =
      std::min(g_w / (bounds.x1 - bounds.x0), g_h / (bounds.y1 - bounds.y0));
  fz_matrix ctm = fz_scale(s, s);
  fz_irect box = fz_round_rect(fz_transform_rect(bounds, ctm));
  out.w = box.x1 - box.x0;
  out.h = box.y1 - box.y0;
  auto buf = std::make_shared<std::vector<unsigned char>>(
      static_cast<size_t>(out.w) * out.h * 4);
  out.bgrx = buf;

  bool ok = true;
  fz_pixmap *pix = nullptr;
  fz_device *dev = nullptr;
  fz_var(pix);
  fz_var(dev);
  fz_try(ctx) {
    pix = fz_new_pixmap_with_bbox_and_data(ctx, fz_device_bgr(ctx), box,
                                           nullptr, 1, buf->data());
    fz_clear_pixmap_with_value(ctx, pix, 0xff);
    dev = fz_new_draw_device(ctx, fz_identity, pix);
    fz_run_page(ctx, page, dev, ctm, nullptr);
    fz_close_device(ctx, dev);
  }
  fz_always(ctx) {
    fz_drop_device(ctx, dev);
    fz_drop_pixmap(ctx, pix);
    fz_drop_page(ctx, page);
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "mupdf: render page %d: %s\n", n, fz_caught_message(ctx));
    ok = false;
  }
  return ok;
}

void worker() {
  fz_context *ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
  if (!ctx) {
    LOG(PRI_ERR, "mupdf: no context\n");
    return;
  }
  fz_register_document_handlers(ctx);

  fz_document *doc = nullptr;
  std::string open_path;
  int count = 0;
  std::map<int, Raster> cache;

  for (;;) {
    Request req;
    {
      std::unique_lock<std::mutex> lk(g_mu);
      g_cv.wait(lk, [] { return g_pending; });
      req = g_req;
      g_pending = false;
    }

    if (req.reopen || req.path != open_path) {
      fz_drop_document(ctx, doc);
      count = 0;
      doc = open_doc(ctx, req.path.c_str(), &count);
      open_path = req.path;
      cache.clear();
      LOG(PRI_INF, "mupdf: opened %s (%d pages)\n", req.path.c_str(), count);
    }

    // One page above the top for scrolling back, and enough below that any
    // scroll within the top page stays covered.
    Strip strip{std::max(0, req.page - 1), {}};
    std::map<int, Raster> kept;
    bool ok = false;
    size_t published = 0;
    auto publish = [&] {
      published = strip.pages.size();
      post_to_main([req, count, ok, strip] {
        doc_detail::finish(req.gen, count, &g_metadata, ok,
                           [&] { g_strip = strip; });
      });
    };

    for (int n = strip.first, below = 0; doc && n < count && below < g_h;
         n++) {
      Raster r;
      if (auto it = cache.find(n); it != cache.end())
        r = it->second;
      else if (!render_page(ctx, doc, n, r)) {
        if (n >= req.page)
          break;
        strip = Strip{n + 1, {}};
        continue;
      }
      kept[n] = r;
      strip.pages.push_back(r);
      if (n > req.page)
        below += r.h + Strip::GAP;
      if (n == req.page) {
        ok = true;
        publish();
      }
    }
    cache = std::move(kept);
    if (!ok || strip.pages.size() != published)
      publish();
  }
}

const Raster *strip_page(int n) {
  const int i = n - g_strip.first;
  return i >= 0 && i < static_cast<int>(g_strip.pages.size())
             ? &g_strip.pages[i]
             : nullptr;
}

int stride(int n) { return strip_page(n)->h + Strip::GAP; }

struct MupdfBackend : doc_detail::Backend {
  void start(int w, int h) override {
    g_w = w;
    g_h = h;
    g_metadata.document_title.reserve(META_BUFSIZE);
    g_metadata.document_title.clear();
    g_metadata.format.reserve(META_BUFSIZE);
    g_metadata.format.clear();
    g_metadata.document_title.reserve(META_BUFSIZE);
    g_metadata.document_title.clear();
    g_metadata.author.reserve(META_BUFSIZE);
    g_metadata.author.clear();
    g_metadata.subject.reserve(META_BUFSIZE);
    g_metadata.subject.clear();
    g_metadata.keywords.reserve(META_BUFSIZE);
    g_metadata.keywords.clear();
    g_metadata.creator.reserve(META_BUFSIZE);
    g_metadata.creator.clear();
    g_metadata.producer.reserve(META_BUFSIZE);
    g_metadata.producer.clear();
    std::thread(worker).detach();
  }

  void request(unsigned gen, const std::string &path, int page,
               bool reopen) override {
    if (reopen)
      g_strip = Strip{};
    {
      std::lock_guard<std::mutex> lk(g_mu);
      // A goto coalesced over an unread open must keep its reopen.
      reopen = reopen || (g_pending && g_req.reopen);
      g_req = Request{gen, path, page, reopen};
      g_pending = true;
    }
    g_cv.notify_one();
  }

  void close() override { g_strip = Strip{}; }

  void scroll(Doc &d, int dy) override {
    if (!strip_page(d.page))
      return;
    int page = d.page;
    int y = static_cast<int>(d.scroll * stride(page)) + dy;
    while (y < 0 && strip_page(page - 1))
      y += stride(--page);
    while (y >= stride(page) && page + 1 < d.page_count &&
           strip_page(page + 1))
      y -= stride(page++);

    // Unrendered pages before the end mean there's more below, so only clamp
    // once the strip reaches the last page.
    int extent = -Strip::GAP;
    for (int n = page; n < d.page_count; n++) {
      if (!strip_page(n)) {
        extent = INT_MAX;
        break;
      }
      extent += stride(n);
    }
    if (extent != INT_MAX)
      y = std::min(y, extent - g_h);
    d.page = page;
    d.scroll = static_cast<float>(std::max(y, 0)) / stride(page);
  }
};

} // namespace

namespace doc_detail {
Backend &mupdf_backend() {
  static MupdfBackend b;
  return b;
}
} // namespace doc_detail

const Strip &mupdf_strip() { return g_strip; }

} // namespace ui
