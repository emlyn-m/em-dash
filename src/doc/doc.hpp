#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Format-agnostic document state. Each DocKind is served by a backend in
// doc/<kind>.cpp which owns its own rendered output; results land on the main
// thread as with weather.
namespace ui {

// Doubles as the viewer screen's notebook page index.
enum DocKind { DOC_NONE = -1, DOC_PAGED = 0, DOC_TEXT, DOC_IMAGE, N_DOC_KINDS };

struct Raster {
  int w = 0, h = 0;
  // BGRX, stride w * 4 - drops straight into a CAIRO_FORMAT_RGB24 surface.
  std::shared_ptr<const std::vector<unsigned char>> bgrx;
};

struct Doc {
  DocKind kind = DOC_NONE;
  int page = 0;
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

// Kind comes from content only - paths are opaque, never read for info.
// False (and nothing changes) if no backend handles the content.
bool doc_open(const std::string &path);
void doc_goto(int page);

// Pulls a document from LOG_IP:LOG_PORT (read until EOF) into `path`, then
// opens it. Serve with e.g. `nc -lN <port> < doc.pdf`.
void doc_fetch(const std::string &path);

// Main-thread only.
const Doc &doc_state();

// Per-backend output, main-thread only.
const Raster &mupdf_page();
const Raster &image_raster();
std::string_view text_page();

} // namespace ui
