#pragma once

#include "doc/doc.hpp"

#include <functional>
#include <string>

namespace ui {
namespace doc_detail {

struct Backend {
  virtual ~Backend() = default;
  virtual void start(int w, int h) = 0;
  // Must eventually finish(gen, ...) on the main thread, even on failure, or
  // the doc stays `loading` forever.
  virtual void request(unsigned gen, const std::string &path, int page,
                       bool reopen) = 0;
  virtual void close() {}
  // Main thread only - triggers request()
  virtual void scroll(Doc &, int) {}
};

Backend &mupdf_backend();
Backend &text_backend();
Backend &image_backend();

// Main thread. `apply` swaps in the backend's output and is skipped (along
// with the result) if a newer request has superseded `gen`.
void finish(unsigned gen, int page_count, void *metadata, bool ok,
            const std::function<void()> &apply);

Doc &state();
void notify();

} // namespace doc_detail
} // namespace ui
