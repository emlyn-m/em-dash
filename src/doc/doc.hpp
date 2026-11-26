#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

// MuPDF-backed documents (pdf, epub, cbz, xps, fb2). Same pattern as weather:
// one worker owns the fz_context, results land on the main thread.
namespace ui {

struct DocPage {
  int index = -1;
  int w = 0, h = 0;
  // BGRX, stride w * 4 - drops straight into a CAIRO_FORMAT_RGB24 surface.
  std::shared_ptr<const std::vector<unsigned char>> bgrx;
};

struct Doc {
  std::string path;
  int page = 0;
  int page_count = 0;
  bool loading = false;
  bool failed = false;
  DocPage rendered;

  bool fetching = false;
  bool fetch_failed = false;
};

// Pages are fit into (w, h). Call once.
void doc_start(int w, int h, std::function<void()> on_update);

// Pulls a document from LOG_IP:LOG_PORT (read until EOF) into `path`, then
// opens it. Serve with e.g. `nc -lN <port> < doc.pdf`.
void doc_fetch(const std::string &path);
void doc_open(const std::string &path);
void doc_goto(int page);

// Main-thread only.
const Doc &doc_state();

} // namespace ui
