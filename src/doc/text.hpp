#pragma once

#include "doc/doc.hpp"
namespace ui {

enum TextEncoding {
  ENC_UNKNOWN,
  ENC_ASCII,
  ENC_UTF8,
  ENC_UTF16_LE_BOM,
  ENC_UTF16_BE_BOM
};

struct TextMeta {
  DocKind kind = DocKind::DOC_TEXT;
  TextEncoding enc;
  unsigned long length;
};

} // namespace ui
