#pragma once

#include "doc/doc.hpp"
#include <string>
namespace ui {

struct MupdfMeta {
  DocKind kind = DocKind::DOC_PAGED;
  std::string format;
  std::string document_title;
  std::string author;
  std::string subject;
  std::string keywords;
  std::string creator;
  std::string producer;
  time_t created_at;
  time_t modified_at;
};

} // namespace ui
