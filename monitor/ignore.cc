#include "monitor/ignore.h"

#include <algorithm>
#include <fnmatch.h>
#include <utility>

namespace cottontail::monitor {
namespace {

std::vector<std::string> components(const std::string &s) {
  std::vector<std::string> parts;
  size_t start = 0;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i == s.size() || s[i] == '/') {
      parts.push_back(s.substr(start, i - start));
      start = i + 1;
    }
  }
  return parts;
}

bool globstar(const std::string &part) {
  return part.size() >= 2 && part.find_first_not_of('*') == std::string::npos;
}

// Each position records a reachable component boundary in the candidate.
// A middle ** consumes zero or more components; a trailing /** needs one.
bool match_parts(const std::vector<std::string> &pattern,
                 const std::vector<std::string> &path) {
  std::vector<bool> reachable(path.size() + 1);
  reachable[0] = true;
  for (size_t i = 0; i < pattern.size(); ++i) {
    if (globstar(pattern[i])) {
      if (i + 1 == pattern.size())
        return std::find(reachable.begin(), reachable.end() - 1, true) !=
               reachable.end() - 1;
      for (size_t j = 1; j <= path.size(); ++j)
        reachable[j] = reachable[j] || reachable[j - 1];
    } else {
      for (size_t j = path.size(); j > 0; --j)
        reachable[j] = reachable[j - 1] &&
                       fnmatch(pattern[i].c_str(), path[j - 1].c_str(), 0) == 0;
      reachable[0] = false;
    }
  }
  return reachable.back();
}

} // namespace

void Ignore::add(std::string line) {
  if (line.ends_with('\r'))
    line.pop_back();
  while (line.ends_with(' ')) {
    size_t start = line.size() - 1;
    while (start > 0 && line[start - 1] == '\\')
      --start;
    if ((line.size() - 1 - start) % 2 != 0)
      break;
    line.pop_back();
  }
  if (line.empty() || line.front() == '#')
    return;
  Rule rule;
  rule.result = Match::exclude;
  if (line.front() == '!') {
    rule.result = Match::include;
    line.erase(0, 1);
  }
  rule.directory = line.ends_with('/');
  if (rule.directory)
    line.pop_back();
  rule.basename = line.find('/') == std::string::npos;
  if (line.starts_with('/'))
    line.erase(0, 1);
  if (line.empty())
    return;
  rule.pattern = std::move(line);
  if (!rule.basename && rule.pattern.find("**") != std::string::npos) {
    rule.parts = components(rule.pattern);
    // An escaped slash still separates components. Remove only its escape.
    for (size_t i = 0; i + 1 < rule.parts.size(); ++i) {
      auto &part = rule.parts[i];
      size_t end = part.size();
      while (end > 0 && part[end - 1] == '\\')
        --end;
      if ((part.size() - end) % 2 != 0)
        part.pop_back();
    }
  }
  rules_.push_back(std::move(rule));
}

Ignore::Match Ignore::match(const std::string &path, bool directory) const {
  const size_t slash = path.rfind('/');
  const char *basename = path.c_str();
  if (slash != std::string::npos)
    basename += slash + 1;
  std::vector<std::string> parts;
  for (auto it = rules_.rbegin(); it != rules_.rend(); ++it) {
    if (it->directory && !directory)
      continue;
    if (it->parts.empty()) {
      if (fnmatch(it->pattern.c_str(), it->basename ? basename : path.c_str(),
                  FNM_PATHNAME) == 0)
        return it->result;
    } else {
      if (parts.empty())
        parts = components(path);
      if (match_parts(it->parts, parts))
        return it->result;
    }
  }
  return Match::none;
}

} // namespace cottontail::monitor
