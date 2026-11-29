#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Format-agnostic document state. Each DocKind is served by a backend in
// doc/<kind>.cpp which owns its own rendered output; results land on the main
// thread (see weather).
namespace ui {

enum DocKind { DOC_NONE = -1, DOC_PAGED = 0, DOC_TEXT, DOC_IMAGE, N_DOC_KINDS };

struct Raster {
  int w = 0, h = 0;
  // BGRX, stride w * 4 - drops straight into a CAIRO_FORMAT_RGB24 surface.
  std::shared_ptr<const std::vector<unsigned char>> bgrx;
};

// Consecutive rendered pages starting at page `first`.
struct Strip {
  static constexpr int GAP = 12;
  int first = 0;
  std::vector<Raster> pages;
};

struct Doc {
  DocKind kind = DOC_NONE;
  int page = 0;
  // Fraction [0, 1) of `page`'s stride (height + GAP) scrolled above the
  // viewport
  float scroll = 0;
  int page_count = 0;
  bool rendering = false;
  bool failed = false;
  bool unsupported = false;

  bool fetching = false;
  bool fetch_failed = false;
  void *metadata = 0;
};

// Content is fit into (w, h). Call once.
void doc_start(int w, int h, std::function<void()> on_update);

bool doc_open(const std::string &path);
void doc_goto(int page);
void doc_scroll(int dy);

void doc_fetch(const std::string &path, const char *host, int port);

// Main-thread only.
const Doc &doc_state();

// Per-backend output, main-thread only.
const Strip &mupdf_strip();
const Raster &image_raster();
// Visible lines; Doc::page is the top line.
std::string_view text_window();

} // namespace ui
