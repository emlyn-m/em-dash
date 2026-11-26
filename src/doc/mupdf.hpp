#pragma once

#include "doc/doc.hpp"
#include <ctime>
#include <string>
namespace ui {

struct MupdfMeta {
  DocKind kind = DocKind::DOC_PAGED;
  std::string format;
  long size_bytes = 0;
  std::string document_title;
  std::string author;
  std::string subject;
  std::string keywords;
  std::string creator;
  std::string producer;
  // 0 if absent or unparseable.
  time_t created_at = 0;
  time_t modified_at = 0;
};

} // namespace ui
