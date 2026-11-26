#include "doc/mupdf.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <ctime>
#include <mupdf/fitz.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

namespace ui {

namespace {

constexpr float REFLOW_EM = 24;
constexpr int META_BUFSIZE = 256;
constexpr size_t STORE_BYTES = 24 << 20;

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

// "D:YYYYMMDDHHmmSS+HH'mm'" - all but year optional
time_t parse_pdf_date(const char *s) {
  if (s[0] == 'D' && s[1] == ':')
    s += 2;
  auto digits = [&s](int n, int &out) {
    for (int i = 0; i < n; i++)
      if (!isdigit((unsigned char)s[i]))
        return false;
    out = 0;
    for (int i = 0; i < n; i++)
      out = out * 10 + (*s++ - '0');
    return true;
  };

  struct tm t{};
  int year, mon = 1;
  t.tm_mday = 1;
  if (!digits(4, year))
    return 0;
  digits(2, mon) && digits(2, t.tm_mday) && digits(2, t.tm_hour) &&
      digits(2, t.tm_min) && digits(2, t.tm_sec);
  t.tm_year = year - 1900;
  t.tm_mon = mon - 1;

  const int sign = *s == '+' ? 1 : *s == '-' ? -1 : 0;
  int off_h = 0, off_m = 0;
  if (sign && (s++, digits(2, off_h))) {
    if (*s == '\'')
      s++;
    digits(2, off_m);
  }
  return timegm(&t) - sign * (off_h * 3600 + off_m * 60);
}

// fz_try is setjmp/longjmp: nothing with a destructor may begin its lifetime
// inside one, and returning from inside fz_try corrupts mupdf's error stack.
fz_document *open_doc(fz_context *ctx, const char *path, int *count,
                      MupdfMeta &meta) {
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
    *count = 0;
    return nullptr;
  }

  struct stat st;
  if (stat(path, &st) == 0)
    meta.size_bytes = (long)st.st_size;

  meta.format = meta_buf_format;
  meta.document_title = meta_buf_title;
  meta.author = meta_buf_author;
  meta.subject = meta_buf_subject;
  meta.keywords = meta_buf_keywords;
  meta.creator = meta_buf_creator;
  meta.producer = meta_buf_producer;
  meta.created_at = parse_pdf_date(meta_buf_created_at);
  meta.modified_at = parse_pdf_date(meta_buf_modified_at);

  return doc;
}

bool render_page(fz_context *ctx, fz_document *doc, int n, Raster &out) {
  out = Raster{g_w, g_h, nullptr};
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
  if (fz_is_empty_rect(bounds) || fz_is_empty_irect(box)) {
    LOG(PRI_ERR, "mupdf: page %d has no area\n", n);
    fz_drop_page(ctx, page);
    return false;
  }
  out.w = box.x1 - box.x0;
  out.h = box.y1 - box.y0;
  auto buf = std::make_shared<std::vector<unsigned char>>(
      static_cast<size_t>(out.w) * out.h * 4);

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
  if (ok)
    out.bgrx = buf;
  return ok;
}

fz_context *new_context() {
  fz_context *ctx = fz_new_context(nullptr, nullptr, STORE_BYTES);
  if (!ctx) {
    LOG(PRI_ERR, "mupdf: no context\n");
    return nullptr;
  }
  bool ok = true;
  fz_try(ctx) fz_register_document_handlers(ctx);
  fz_catch(ctx) {
    LOG(PRI_ERR, "mupdf: no handlers: %s\n", fz_caught_message(ctx));
    ok = false;
  }
  if (!ok) {
    fz_drop_context(ctx);
    return nullptr;
  }
  return ctx;
}

void worker() {
  fz_context *ctx = nullptr;
  fz_document *doc = nullptr;
  std::string open_path;
  int count = 0;
  std::map<int, Raster> cache;
  MupdfMeta meta;

  for (;;) {
    Request req;
    {
      std::unique_lock<std::mutex> lk(g_mu);
      g_cv.wait(lk, [] { return g_pending; });
      req = g_req;
      g_pending = false;
    }

    if (req.reopen || req.path != open_path) {
      if (ctx)
        fz_drop_document(ctx, doc);
      doc = nullptr;
      open_path = req.path;
      count = 0;
      meta = {};
      cache.clear();
      if (req.path.empty()) {
        fz_drop_context(ctx);
        ctx = nullptr;
        continue;
      }
      if (ctx || (ctx = new_context()))
        doc = open_doc(ctx, req.path.c_str(), &count, meta);
      LOG(PRI_INF, "mupdf: opened %s (%d pages)\n", req.path.c_str(), count);
    }

    // One page above the top for scrolling back, and enough below that any
    // scroll within the top page stays covered.
    Strip strip{std::max(0, req.page - 1), {}};
    std::map<int, Raster> kept;
    const bool ok = doc && req.page < count;
    size_t published = 0;
    auto publish = [&] {
      published = strip.pages.size();
      post_to_main([req, count, ok, strip, meta] {
        doc_detail::finish(req.gen, count, ok ? &g_metadata : nullptr, ok, [&] {
          g_strip = strip;
          g_metadata = meta;
        });
      });
    };

    for (int n = strip.first, below = 0;
         ok && n < count && below < g_h + Strip::GAP; n++) {
      Raster r;
      if (auto it = cache.find(n); it != cache.end())
        r = it->second;
      else
        render_page(ctx, doc, n, r);
      kept[n] = r;
      strip.pages.push_back(r);
      if (n > req.page)
        below += r.h + Strip::GAP;
      if (n >= req.page && !published && !cache.count(n + 1))
        publish();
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

  void close() override {
    g_strip = Strip{};
    {
      std::lock_guard<std::mutex> lk(g_mu);
      g_req = Request{0, "", 0, true};
      g_pending = true;
    }
    g_cv.notify_one();
  }

  void scroll(Doc &d, int dy) override {
    if (!strip_page(d.page))
      return;
    int page = d.page;
    int y = static_cast<int>(std::lround(d.scroll * stride(page))) + dy;
    while (y < 0 && strip_page(page - 1))
      y += stride(--page);

    int extent = -Strip::GAP;
    for (int n = page; strip_page(n); n++)
      extent += stride(n);
    // y - dy: the strip can shrink under us mid-render, don't jump back.
    y = std::min(y, std::max(extent - g_h, y - dy));

    while (y >= stride(page) && strip_page(page + 1))
      y -= stride(page++);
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
