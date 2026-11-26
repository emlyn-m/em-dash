#include "doc/doc.hpp"

#include "config.hpp"
#include "dispatch.hpp"
#include "log.hpp"

#include <mupdf/fitz.h>

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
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

Doc g_doc;
std::function<void()> g_on_update;
unsigned g_gen = 0;
int g_w = 0, g_h = 0;

std::mutex g_mu;
std::condition_variable g_cv;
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
    LOG(PRI_ERR, "doc: open %s: %s\n", path, fz_caught_message(ctx));
    fz_drop_document(ctx, doc);
    return nullptr;
  }
  return doc;
}

bool render_page(fz_context *ctx, fz_document *doc, int n, DocPage &out) {
  fz_page *page = nullptr;
  fz_rect bounds;
  fz_var(page);
  fz_try(ctx) {
    page = fz_load_page(ctx, doc, n);
    bounds = fz_bound_page(ctx, page);
  }
  fz_catch(ctx) {
    LOG(PRI_ERR, "doc: load page %d: %s\n", n, fz_caught_message(ctx));
    fz_drop_page(ctx, page);
    return false;
  }

  float s =
      std::min(g_w / (bounds.x1 - bounds.x0), g_h / (bounds.y1 - bounds.y0));
  fz_matrix ctm = fz_scale(s, s);
  fz_irect box = fz_round_rect(fz_transform_rect(bounds, ctm));
  out.index = n;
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
    LOG(PRI_ERR, "doc: render page %d: %s\n", n, fz_caught_message(ctx));
    ok = false;
  }
  return ok;
}

void doc_worker() {
  fz_context *ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
  if (!ctx) {
    LOG(PRI_ERR, "doc: no mupdf context\n");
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
      LOG(PRI_INF, "doc: opened %s (%d pages)\n", req.path.c_str(), count);
    }

    DocPage page;
    bool ok = doc && req.page < count && render_page(ctx, doc, req.page, page);
    post_to_main([req, count, ok, page = std::move(page)] {
      if (req.gen != g_gen)
        return;
      g_doc.page_count = count;
      g_doc.loading = false;
      g_doc.failed = !ok;
      if (ok)
        g_doc.rendered = page;
      if (g_on_update)
        g_on_update();
    });
  }
}

int connect_to(const char *host, int port, int timeout_sec) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char port_buf[6];
  snprintf(port_buf, sizeof port_buf, "%d", port);

  addrinfo *res;
  if (getaddrinfo(host, port_buf, &hints, &res)) {
    LOG(PRI_ERR, "doc: getaddrinfo failed for %s\n", host);
    return -1;
  }
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd >= 0) {
    timeval tv{timeout_sec, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // bounds connect()
    if (connect(fd, res->ai_addr, res->ai_addrlen)) {
      close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(res);
  if (fd < 0)
    LOG(PRI_ERR, "doc: connect failed to %s:%d\n", host, port);
  return fd;
}

// fetch to tmp file + swap to not corrupt file while shown
bool fetch_to(const std::string &path, const char *host, int port,
              int timeout_sec) {
  int fd = connect_to(host, port, timeout_sec);
  if (fd < 0)
    return false;

  std::string part = path + ".part";
  FILE *out = fopen(part.c_str(), "wb");
  if (!out) {
    LOG(PRI_ERR, "doc: can't write %s\n", part.c_str());
    close(fd);
    return false;
  }

  char buf[16384];
  size_t total = 0;
  ssize_t got;
  while ((got = recv(fd, buf, sizeof buf, 0)) > 0) {
    fwrite(buf, 1, got, out);
    total += got;
  }
  close(fd);
  bool ok = fclose(out) == 0 && got == 0 && total > 0;

  if (!ok || rename(part.c_str(), path.c_str())) {
    LOG(PRI_ERR, "doc: fetch failed (%zu bytes, %s)\n", total,
        got < 0 ? strerror(errno) : "eof");
    remove(part.c_str());
    return false;
  }
  LOG(PRI_INF, "doc: fetched %zu bytes into %s\n", total, path.c_str());
  return true;
}

void request(bool reopen = false) {
  g_doc.loading = true;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    // A goto coalesced over an unread open must keep its reopen.
    reopen = reopen || (g_pending && g_req.reopen);
    g_req = Request{++g_gen, g_doc.path, g_doc.page, reopen};
    g_pending = true;
  }
  g_cv.notify_one();
  if (g_on_update)
    g_on_update();
}

} // namespace

void doc_start(int w, int h, std::function<void()> on_update) {
  g_w = w;
  g_h = h;
  g_on_update = std::move(on_update);
  std::thread(doc_worker).detach();
}

void doc_open(const std::string &path) {
  g_doc.path = path;
  g_doc.page = 0;
  g_doc.page_count = 0;
  g_doc.failed = false;
  g_doc.rendered = DocPage{};
  request(true);
}

void doc_fetch(const std::string &path) {
  if (g_doc.fetching)
    return;
  const char *host = get_attr_str("LOG_IP");
  if (!host) {
    LOG(PRI_ERR, "doc: no LOG_IP to fetch from\n");
    g_doc.fetch_failed = true;
    if (g_on_update)
      g_on_update();
    return;
  }
  g_doc.fetching = true;
  g_doc.fetch_failed = false;
  if (g_on_update)
    g_on_update();

  std::thread([path, host = std::string(host),
               port = (int)get_attr_long("LOG_PORT"),
               timeout = (int)get_attr_long("SHELL_TIMEOUT")] {
    bool ok = fetch_to(path, host.c_str(), port, timeout);
    post_to_main([path, ok] {
      g_doc.fetching = false;
      g_doc.fetch_failed = !ok;
      if (ok)
        doc_open(path);
      else if (g_on_update)
        g_on_update();
    });
  }).detach();
}

void doc_goto(int page) {
  if (g_doc.page_count <= 0)
    return;
  page = std::clamp(page, 0, g_doc.page_count - 1);
  if (page == g_doc.page)
    return;
  g_doc.page = page;
  request();
}

const Doc &doc_state() { return g_doc; }

} // namespace ui
