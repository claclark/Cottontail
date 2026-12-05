#include "meadowlark/meadowlark.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace cottontail::meadowlark {
namespace {

bool tar_header(std::string_view bytes) {
  if (bytes.size() < 512 || bytes.substr(257, 5) != "ustar")
    return false;
  auto field = bytes.substr(148, 8);
  auto first = field.find_first_not_of(' ');
  if (first == field.npos)
    return false;
  field.remove_prefix(first);
  unsigned stored;
  auto result =
      std::from_chars(field.data(), field.data() + field.size(), stored, 8);
  if (result.ec != std::errc())
    return false;
  for (auto p = result.ptr; p != field.data() + field.size(); ++p)
    if (*p != '\0' && *p != ' ')
      return false;
  unsigned sum = 8 * ' ';
  for (size_t i = 0; i < 512; ++i)
    if (i < 148 || i >= 156)
      sum += static_cast<unsigned char>(bytes[i]);
  return sum == stored;
}

bool utf8_sample(std::string_view bytes) {
  for (size_t i = 0; i < bytes.size();) {
    unsigned char lead = bytes[i++];
    if (lead < 0x80)
      continue;
    if (lead < 0xc2 || lead > 0xf4)
      return false;
    size_t following = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
    if (i == bytes.size())
      break;
    unsigned char second = bytes[i];
    // Exclude overlong encodings, surrogates, and values above U+10FFFF.
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
      return false;
    for (size_t j = 0; j < following && i < bytes.size(); ++j)
      if ((static_cast<unsigned char>(bytes[i++]) & 0xc0) != 0x80)
        return false;
  }
  return true;
}
} // namespace

InputType classify(const std::string &filename, std::string *error) {
  std::string extension = std::filesystem::path(filename).extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  static constexpr std::string_view skip[] = {
      ".pdf",  ".doc", ".docx", ".xls", ".xlsx", ".ppt",
      ".pptx", ".zip", ".gz",   ".bz2", ".xz",   ".tar",
      ".png",  ".jpg", ".jpeg", ".gif", ".mp3",  ".mp4"};
  if (std::ranges::find(skip, extension) != std::end(skip)) {
    safe_error(error) = "Unsupported file extension: " + extension;
    return InputType::NONE;
  }

  std::ifstream input(filename, std::ios::binary);
  if (!input) {
    safe_error(error) = "Cannot open file: " + filename;
    return InputType::NONE;
  }
  std::array<char, 8192> buffer;
  input.read(buffer.data(), buffer.size());
  if (input.bad() || (input.fail() && !input.eof())) {
    safe_error(error) = "Cannot read file: " + filename;
    return InputType::NONE;
  }
  std::string_view contents(buffer.data(), input.gcount());
  using namespace std::string_view_literals;
  if (contents.starts_with("%PDF-") || contents.starts_with("PK\x03\x04") ||
      contents.starts_with("PK\x05\x06") ||
      contents.starts_with("PK\x07\x08") ||
      contents.starts_with("SQLite format 3\0"sv) ||
      contents.starts_with("\177ELF") || contents.starts_with("{\\rtf") ||
      contents.starts_with("%!PS-Adobe-") || tar_header(contents)) {
    safe_error(error) = "File header identifies an unsupported format";
    return InputType::NONE;
  }
  if (!utf8_sample(contents)) {
    safe_error(error) = "File sample contains invalid UTF-8";
    return InputType::NONE;
  }
  if (extension == ".jsonl")
    return InputType::JSONL;
  if (extension == ".json")
    return InputType::JSON;
  if (extension == ".tsv")
    return InputType::TSV;
  static constexpr std::string_view code[] = {
      ".c",  ".cc",   ".cpp", ".cxx", ".h",  ".hh", ".hpp", ".hxx",
      ".go", ".java", ".js",  ".py",  ".rs", ".sh", ".ts"};
  if (std::ranges::find(code, extension) != std::end(code))
    return InputType::CODE;
  return InputType::TEXT;
}
} // namespace cottontail::meadowlark
