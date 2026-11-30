#ifndef COTTONTAIL_MONITOR_IGNORE_H_
#define COTTONTAIL_MONITOR_IGNORE_H_

#include <string>
#include <vector>

namespace cottontail::monitor {

class Ignore {
public:
  enum class Match { none, exclude, include };
  void add(std::string line);
  // Path is relative to the directory containing this set of rules.
  Match match(const std::string &path, bool directory) const;

private:
  struct Rule {
    std::string pattern;
    bool directory, basename;
    Match result;
    std::vector<std::string> parts;
  };
  std::vector<Rule> rules_;
};

} // namespace cottontail::monitor
#endif // COTTONTAIL_MONITOR_IGNORE_H_
