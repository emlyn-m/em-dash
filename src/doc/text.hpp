#pragma once

#include "doc/doc.hpp"
namespace ui {

constexpr int TEXT_PAD = 40;
constexpr double TEXT_PX = 14;

enum TextEncoding {
  ENC_UNKNOWN,
  ENC_ASCII,
  ENC_UTF8_BOM,
  ENC_UTF8,
  ENC_UTF16,
  ENC_UTF16_LE_BOM,
  ENC_UTF16_BE_BOM,
  ENC_CP1252
};

struct TextMeta {
  DocKind kind = DocKind::DOC_TEXT;
  TextEncoding enc = ENC_UNKNOWN;
  unsigned long size_bytes = 0;
  unsigned long true_length = 0;
  bool truncated = false;
};

TextEncoding detect_enc(const std::string &body);

} // namespace ui
