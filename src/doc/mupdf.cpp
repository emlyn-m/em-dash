#include "doc/mupdf.hpp"
#include "doc/backend.hpp"

#include "dispatch.hpp"
#include "log.hpp"

#include <mupdf/fitz.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace ui {

namespace {

constexpr float REFLOW_EM = 24;

struct Request {
  unsigned gen;
  std::string path;
  int page;
  bool reopen;
};

Raster g_page;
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
  fz_document *doc = nullptr;
  fz_var(doc);
  fz_try(ctx) {
    doc = fz_open_document(ctx, path);
    if (fz_is_document_reflowable(ctx, doc))
      fz_layout_document(ctx, doc, g_w, g_h, REFLOW_EM);
    *count = fz_count_pages(ctx, doc);
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "mupdf: open %s: %s\n", path, fz_caught_message(ctx));
    fz_drop_document(ctx, doc);
    return nullptr;
  }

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
      LOG(PRI_INF, "mupdf: opened %s (%d pages)\n", req.path.c_str(), count);
    }

    Raster page;
    bool ok = doc && req.page < count && render_page(ctx, doc, req.page, page);
    post_to_main([req, count, ok, page = std::move(page)] {
      doc_detail::finish(req.gen, count, &g_metadata, ok, [&] {
        if (ok)
          g_page = page;
      });
    });
  }
}

struct MupdfBackend : doc_detail::Backend {
  void start(int w, int h) override {
    g_w = w;
    g_h = h;
    std::thread(worker).detach();
  }

  void request(unsigned gen, const std::string &path, int page,
               bool reopen) override {
    if (reopen)
      g_page = Raster{};
    {
      std::lock_guard<std::mutex> lk(g_mu);
      // A goto coalesced over an unread open must keep its reopen.
      reopen = reopen || (g_pending && g_req.reopen);
      g_req = Request{gen, path, page, reopen};
      g_pending = true;
    }
    g_cv.notify_one();
  }

  void close() override { g_page = Raster{}; }
};

} // namespace

namespace doc_detail {
Backend &mupdf_backend() {
  static MupdfBackend b;
  return b;
}
} // namespace doc_detail

const Raster &mupdf_page() { return g_page; }

} // namespace ui
