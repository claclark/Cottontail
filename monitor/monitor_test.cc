#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "monitor/monitor.h"
#include "gtest/gtest.h"

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

class MonitorTest : public ::testing::Test {
protected:
  void SetUp() override {
    const char *tmp = std::getenv("TEST_TMPDIR");
    fs::path base = tmp ? fs::path(tmp) : fs::temp_directory_path();
    std::string pattern = (base / "monitor-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    temporary_ = pattern;
    root_ = temporary_ / "watched";
    fs::create_directory(root_);
  }

  void start(const std::vector<std::string> &ignore = {},
             const std::vector<std::string> &tracked = {},
             fs::file_time_type cutoff = fs::file_time_type::max()) {
    std::string error;
    monitor_ =
        cottontail::Monitor::make(root_.string(), tracked, ignore,
                                  {".gitignore", ".ignore"}, cutoff, &error);
    ASSERT_NE(monitor_, nullptr) << error;
    reader_ = std::thread([this] {
      for (auto path = monitor_->pop(); !path.empty(); path = monitor_->pop()) {
        std::lock_guard lock(mutex_);
        paths_.insert(path);
        changed_.notify_one();
      }
    });
  }

  void expect_paths(std::multiset<std::string> expected) {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, 8s,
                      [&] { return paths_.size() >= expected.size(); });
    EXPECT_EQ(paths_, expected);
    paths_.clear();
  }

  void expect_quiet() {
    std::unique_lock lock(mutex_);
    EXPECT_FALSE(changed_.wait_for(lock, 1500ms, [&] {
      return !paths_.empty();
    })) << ::testing::PrintToString(paths_);
  }

  void TearDown() override {
    if (monitor_)
      monitor_->stop();
    if (reader_.joinable())
      reader_.join();
    if (!temporary_.empty())
      fs::remove_all(temporary_);
  }

  fs::path temporary_, root_;

private:
  std::shared_ptr<cottontail::Monitor> monitor_;
  std::thread reader_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::multiset<std::string> paths_;
};

TEST_F(MonitorTest, OlderTrackedFilesAreSilent) {
  fs::create_directories(root_ / "sub");
  std::ofstream(root_ / "sub/existing") << "old";
  ASSERT_NO_FATAL_FAILURE(start({"/.meadow/"}, {"sub/existing"}));
  fs::create_directory(root_ / "empty");
  fs::create_directory(root_ / ".meadow");
  std::ofstream(root_ / ".meadow/private") << "hidden";
  fs::create_symlink(root_ / "sub/existing", root_ / "link");
  expect_quiet();

  std::ofstream(root_ / "sub/existing") << "edited";
  std::ofstream(root_ / "added") << "new";
  expect_paths({"./added", "./sub/existing"});
  fs::remove(root_ / "sub/existing");
  expect_paths({"./sub/existing"});
}

TEST_F(MonitorTest, RenamePopulatedDirectory) {
  fs::create_directories(root_ / "old/child");
  fs::create_directories(root_ / "old/.hidden");
  fs::create_directories(root_ / "older");
  std::ofstream(root_ / "old/a");
  std::ofstream(root_ / "old/child/b");
  std::ofstream(root_ / "old/.hidden/c");
  std::ofstream(root_ / "older/unrelated");
  fs::create_directory_symlink(root_ / "older", root_ / "old/link");
  ASSERT_NO_FATAL_FAILURE(
      start({}, {"old/a", "old/child/b", "old/.hidden/c", "older/unrelated"}));

  fs::rename(root_ / "old", root_ / "new");
  expect_paths({"./new/a", "./new/child/b", "./new/.hidden/c", "./old/a",
                "./old/child/b", "./old/.hidden/c"});
  fs::rename(root_ / "new", temporary_ / "outside");
  expect_paths({"./new/a", "./new/child/b", "./new/.hidden/c"});
}

TEST_F(MonitorTest, MoveInAndReplaceFileWithDirectory) {
  fs::create_directories(temporary_ / "incoming/sub");
  std::ofstream(temporary_ / "incoming/sub/file");
  std::ofstream(root_ / "item");
  ASSERT_NO_FATAL_FAILURE(start({}, {"./item"}));

  fs::rename(temporary_ / "incoming", root_ / "incoming");
  expect_paths({"./incoming/sub/file"});

  fs::remove(root_ / "item");
  fs::create_directory(root_ / "item");
  std::ofstream(root_ / "item/child") << "new";
  expect_paths({"./item", "./item/child"});
}

TEST_F(MonitorTest, ExplicitIgnoreOnBothSidesOfMove) {
  fs::create_directories(root_ / ".meadow/sub");
  std::ofstream(root_ / ".meadow/sub/file") << "existing";
  ASSERT_NO_FATAL_FAILURE(start({"/.meadow/", "/*.tmp"}));

  fs::rename(root_ / ".meadow", root_ / ".meadow-old");
  expect_paths({"./.meadow-old/sub/file"});
  fs::rename(root_ / ".meadow-old", root_ / ".meadow");
  expect_paths({"./.meadow-old/sub/file"});

  fs::create_directories(root_ / "nested/.meadow");
  std::ofstream(root_ / "nested/.meadow/file");
  std::ofstream(root_ / "*.tmp");
  std::ofstream(root_ / "other.tmp");
  expect_paths({"./nested/.meadow/file"});
  expect_quiet();
}

TEST_F(MonitorTest, StartupReconcilesTrackedAndNewNames) {
  fs::create_directory(root_ / "out");
  std::ofstream(root_ / ".gitignore") << "out/\n*.tmp\n";
  for (const auto &leaf :
       {"old", "equal", "new", "skip.tmp", "out/known", "out/new"})
    std::ofstream(root_ / leaf) << leaf;
  fs::create_directory_symlink(temporary_, root_ / "link");
  const auto cutoff = fs::last_write_time(root_ / "equal");
  fs::last_write_time(root_ / "old", cutoff - 1h);
  fs::last_write_time(root_ / "new", cutoff - 1h);
  fs::last_write_time(root_ / "out/known", cutoff);
  fs::last_write_time(root_ / ".gitignore", cutoff - 1h);
  ASSERT_NO_FATAL_FAILURE(start({},
                                {".gitignore", "old", "./equal", "x/../equal",
                                 "out//known", "gone", "link/missing"},
                                cutoff));
  expect_paths({"./equal", "./out/known", "./new", "./gone", "./link/missing"});
  expect_quiet();
}

TEST_F(MonitorTest, RuleFilesHaveIndependentEffects) {
  fs::create_directory(root_ / "sub");
  std::ofstream(root_ / ".ignore") << "!.gitignore\n!top.log\n";
  std::ofstream(root_ / "sub/.gitignore") << "*.log\n*.tmp\n";
  std::ofstream(root_ / "sub/top.log") << "higher priority include";
  std::ofstream(root_ / "sub/hidden.tmp") << "initially ignored";
  ASSERT_NO_FATAL_FAILURE(start({}, {".ignore", "sub/.gitignore"}));
  expect_paths({"./sub/top.log"});

  std::ofstream(root_ / "sub/.gitignore") << "*.log\n";
  expect_paths({"./sub/.gitignore", "./sub/hidden.tmp"});
  std::ofstream(root_ / "sub/.gitignore") << "*.tmp\n";
  std::ofstream(root_ / "sub/hidden.tmp") << "still tracked";
  expect_paths({"./sub/.gitignore", "./sub/hidden.tmp"});
}

TEST_F(MonitorTest, TrackedReplacementUnderIgnoredDirectory) {
  fs::create_directory(root_ / "out");
  std::ofstream(root_ / "out/file") << "one";
  ASSERT_NO_FATAL_FAILURE(start({"out/"}, {"./out/file"}));
  fs::remove(root_ / "out/file");
  std::ofstream(root_ / "out/file") << "two";
  expect_paths({"./out/file"});
  std::ofstream(root_ / "out/file") << "three";
  expect_paths({"./out/file"});
}

TEST_F(MonitorTest, PeekAndStop) {
  std::ofstream(root_ / "one");
  std::string error;
  auto monitor = cottontail::Monitor::make(root_.string(), {}, {}, {},
                                           fs::file_time_type::min(), &error);
  ASSERT_NE(monitor, nullptr) << error;
  auto deadline = std::chrono::steady_clock::now() + 8s;
  while (monitor->first().empty() &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(20ms);
  EXPECT_EQ(monitor->first(), "./one");
  monitor->stop();
  EXPECT_EQ(monitor->first(), "./one");
  EXPECT_EQ(monitor->pop(), "./one");
  EXPECT_EQ(monitor->first(), "");
  EXPECT_EQ(monitor->pop(), "");
}

TEST_F(MonitorTest, RejectInvalidSeeds) {
  for (auto name : {"/absolute", "dir/../../escape", "", "."}) {
    std::string error;
    EXPECT_EQ(cottontail::Monitor::make(root_.string(), {name}, {}, {},
                                        fs::file_time_type::min(), &error),
              nullptr);
    EXPECT_FALSE(error.empty());
  }
}

} // namespace
