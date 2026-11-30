#include "monitor/ignore.h"
#include "gtest/gtest.h"

namespace {
using cottontail::monitor::Ignore;
using Match = Ignore::Match;

TEST(Ignore, RelativePathsAndGlobstars) {
  struct Case {
    const char *rule, *path;
    bool directory, excluded;
  };
  Case cases[] = {{"*.txt", "sub/.a.txt", false, true},
                  {"/*.txt", "sub/a.txt", false, false},
                  {"/*.txt", "a.txt", false, true},
                  {"out/", "d/out", true, true},
                  {"out/", "out", false, false},
                  {"a/b", "x/a/b", false, false},
                  {"**/a/b", "a/b", false, true},
                  {"**/a/b", "x/y/a/b", false, true},
                  {"a/**/b", "a/b", false, true},
                  {"a/**/b", "a/x/y/b", false, true},
                  {"a/*/b", "a/x/y/b", false, false},
                  {"a/**", "a", true, false},
                  {"a/**", "a/b/c", false, true},
                  {"x**y", "x/z/y", false, false},
                  {"[[:digit:]][!a-c]?", "3zd", false, true},
                  {"\\#literal", "#literal", false, true},
                  {"\\!literal", "!literal", false, true},
                  {"a\\ ", "a ", false, true},
                  {"a  ", "a", false, true},
                  {"#comment", "#comment", false, false},
                  {"trailing\\", "trailing", false, false}};
  for (auto c : cases) {
    Ignore ig;
    ig.add(c.rule);
    EXPECT_EQ(ig.match(c.path, c.directory),
              c.excluded ? Match::exclude : Match::none)
        << c.rule << " against " << c.path;
  }
}

TEST(Ignore, LastMatchingRuleWins) {
  Ignore ig;
  ig.add("*.log");
  ig.add("!keep.log");
  EXPECT_EQ(ig.match("d/keep.log", false), Match::include);
  ig.add("keep.log");
  EXPECT_EQ(ig.match("d/keep.log", false), Match::exclude);
}
} // namespace
