#pragma once

#include "doc/doc.hpp"
namespace ui {

// Shared by the line-wrapper and the view
constexpr int TEXT_PAD = 40;
constexpr double TEXT_PX = 14;

enum TextEncoding {
  ENC_UNKNOWN,
  ENC_ASCII,
  ENC_UTF8_BOM,
  ENC_UTF8,
  ENC_UTF16,
  ENC_UTF16_LE_BOM,
  ENC_UTF16_BE_BOM
};

struct TextMeta {
  DocKind kind = DocKind::DOC_TEXT;
  TextEncoding enc = ENC_UNKNOWN;
  unsigned long size_bytes = 0;
  unsigned long true_length = 0;
};

TextEncoding detect_enc(const std::string &body);

} // namespace ui
