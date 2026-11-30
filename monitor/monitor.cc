#include "monitor/monitor.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "efsw/efsw.hpp"
#include "monitor/ignore.h"

namespace cottontail {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using monitor::Ignore;
using std::chrono::milliseconds;
constexpr milliseconds initial_delay(1000);
constexpr milliseconds maximum_delay(256000);
constexpr milliseconds history_window(300000);

class Directory {
public:
  Directory(int parent, const char *name) {
    int fd =
        openat(parent, name, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd >= 0) {
      dir_ = fdopendir(fd);
      if (!dir_) {
        int e = errno;
        close(fd);
        errno = e;
      }
    }
  }
  ~Directory() {
    if (dir_)
      closedir(dir_);
  }
  Directory(const Directory &) = delete;
  Directory &operator=(const Directory &) = delete;
  DIR *get() const { return dir_; }
  int fd() const { return dirfd(dir_); }

private:
  DIR *dir_ = nullptr;
};

bool gone(int e) { return e == ENOENT || e == ENOTDIR || e == ELOOP; }

void io_error(const std::string &name) {
  throw std::system_error(errno, std::generic_category(), name);
}

std::string canonical_name(const std::string &raw) {
  fs::path path = fs::path(raw).lexically_normal();
  if (raw.find('\0') != std::string::npos || path.is_absolute() ||
      !path.has_filename() || path == "." || *path.begin() == "..")
    throw std::invalid_argument("Invalid tracked filename: " + raw);
  return "./" + path.generic_string();
}

fs::file_time_type modified(const struct stat &st) {
#ifdef __APPLE__
  auto t = st.st_mtimespec;
#else
  auto t = st.st_mtim;
#endif
  return std::chrono::file_clock::from_sys(
      std::chrono::sys_seconds(std::chrono::seconds(t.tv_sec)) +
      std::chrono::nanoseconds(t.tv_nsec));
}

Ignore read_rules(int parent, const std::string &name) {
  Ignore rules;
  struct stat st;
  if (fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
    if (gone(errno))
      return rules;
    io_error(name);
  }
  if (!S_ISREG(st.st_mode))
    return rules;
  int fd = openat(parent, name.c_str(),
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
  if (fd < 0) {
    if (gone(errno))
      return rules;
    io_error(name);
  }
  FILE *input = fdopen(fd, "r");
  if (!input) {
    close(fd);
    io_error(name);
  }
  std::unique_ptr<FILE, decltype(&fclose)> file(input, fclose);
  if (fstat(fd, &st) < 0)
    io_error(name);
  if (!S_ISREG(st.st_mode))
    return rules;
  std::string line;
  int c;
  bool first = true;
  auto add = [&] {
    if (first && line.starts_with("\xef\xbb\xbf"))
      line.erase(0, 3);
    rules.add(std::move(line));
    line.clear();
    first = false;
  };
  while ((c = getc(input)) != EOF) {
    if (c == '\n')
      add();
    else
      line += static_cast<char>(c);
  }
  if (ferror(input))
    io_error(name);
  add();
  return rules;
}
} // namespace

class Monitor::Impl final : public efsw::FileWatchListener {
public:
  Impl(const fs::path &directory, const std::vector<std::string> &tracked,
       const std::vector<std::string> &patterns,
       const std::vector<std::string> &ignore_files)
      : directory_(directory), root_(AT_FDCWD, directory.c_str()),
        ignore_files_(ignore_files) {
    if (!root_.get())
      io_error(directory.string());
    for (const auto &pattern : patterns)
      direct_.add(pattern);
    for (const auto &name : ignore_files_)
      if (name.empty() || name == "." || name == ".." ||
          name.find('/') != std::string::npos ||
          name.find('\0') != std::string::npos)
        throw std::invalid_argument("Invalid ignore filename: " + name);
    for (const auto &name : tracked)
      files_.insert(canonical_name(name));
  }
  ~Impl() override { stop(); }

  void start(fs::file_time_type cutoff) {
    watcher_ = std::make_unique<efsw::FileWatcher>();
    watcher_->followSymlinks(false);
    if (watcher_->addWatch(directory_.string(), this, true,
                           {{efsw::Options::LinuxProduceSyntheticEvents, 1}}) <=
        0)
      throw std::runtime_error(efsw::Errors::Log::getLastErrorLog());
    std::lock_guard lock(mutex_);
    watcher_->watch();
    refresh(".", root_.fd(), true, cutoff, Clock::now(),
            Clock::time_point::min());
    worker_ = std::thread(&Impl::run, this);
  }

  std::string first() {
    std::lock_guard lock(mutex_);
    return queue_.empty() ? "" : queue_.front();
  }
  std::string pop() {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [this] { return stopped_ || !queue_.empty(); });
    if (queue_.empty())
      return "";
    std::string path = std::move(queue_.front());
    queue_.pop_front();
    queued_.erase(path);
    removed_.erase(path);
    return path;
  }
  void stop() {
    std::call_once(stop_once_, [this] {
      {
        std::lock_guard lock(mutex_);
        stopped_ = true;
      }
      changed_.notify_one();
      ready_.notify_all();
      watcher_.reset();
      if (worker_.joinable())
        worker_.join();
    });
  }

private:
  struct Pending {
    milliseconds delay;
    Clock::time_point deadline;
    std::uint64_t order;
  };
  struct Bounce {
    milliseconds delay;
    Clock::time_point enqueued;
  };

  void load(const std::string &dir, int fd) {
    std::vector<Ignore> rules;
    for (const auto &name : ignore_files_)
      rules.push_back(read_rules(fd, name));
    rules_[dir] = std::move(rules);
  }

  // Highest-priority filename first; within that kind, nearest directory first.
  bool admitted(const std::string &name, bool directory) const {
    auto result = direct_.match(name.substr(2), directory);
    if (result != Ignore::Match::none)
      return result == Ignore::Match::include;
    for (size_t i = ignore_files_.size(); i > 0; --i) {
      for (fs::path base = fs::path(name).parent_path(); !base.empty();
           base = base.parent_path()) {
        auto found = rules_.find(base.string());
        if (found == rules_.end())
          continue;
        result = found->second[i - 1].match(
            name.substr(base.string().size() + 1), directory);
        if (result != Ignore::Match::none)
          return result == Ignore::Match::include;
      }
    }
    return true;
  }

  bool tracked(const std::string &name) const {
    return files_.contains(name) || removed_.contains(name);
  }
  bool tracked_below(const std::string &name) const {
    std::string prefix = name + "/";
    auto it = files_.lower_bound(prefix);
    if (it != files_.end() && it->starts_with(prefix))
      return true;
    auto removed = removed_.lower_bound(prefix);
    return removed != removed_.end() && removed->starts_with(prefix);
  }

  using Inventory = std::map<std::string, fs::file_time_type>;
  void scan(const std::string &base, int fd, bool visible, Inventory *present) {
    // Open a fresh directory stream so repeated scans have independent offsets.
    Directory entries(fd, ".");
    if (!entries.get())
      io_error(base);
    if (visible)
      load(base, fd);
    for (;;) {
      errno = 0;
      auto entry = readdir(entries.get());
      if (!entry) {
        if (errno)
          io_error(base);
        break;
      }
      std::string leaf = entry->d_name;
      if (leaf == "." || leaf == "..")
        continue;
      std::string name = base + "/" + leaf;
      struct stat st;
      if (fstatat(fd, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
        if (gone(errno))
          continue;
        io_error(name);
      }
      const bool dir = S_ISDIR(st.st_mode);
      bool eligible = visible && admitted(name, dir);
      if (dir && (eligible || tracked_below(name))) {
        Directory child(fd, leaf.c_str());
        if (child.get())
          scan(name, child.fd(), eligible, present);
        else if (!gone(errno))
          io_error(name);
      } else if (S_ISREG(st.st_mode) && (eligible || tracked(name))) {
        present->emplace(name, modified(st));
      }
    }
  }

  Clock::time_point refresh(const std::string &base, int fd, bool visible,
                            fs::file_time_type cutoff, Clock::time_point now,
                            Clock::time_point earliest) {
    Inventory present;
    if (fd >= 0)
      scan(base, fd, visible, &present);
    auto latest = earliest;
    for (const auto &[name, mtime] : present)
      if (files_.insert(name).second || mtime >= cutoff)
        latest = std::max(latest, schedule(name, now, earliest));
    const std::string prefix = base + "/";
    for (auto it = files_.lower_bound(prefix);
         it != files_.end() && it->starts_with(prefix);) {
      if (present.contains(*it)) {
        ++it;
      } else {
        latest = std::max(latest, schedule(*it, now, earliest));
        removed_.insert(*it);
        it = files_.erase(it);
      }
    }
    return latest;
  }

  Clock::time_point reconcile(const fs::path &event, bool report_existing,
                              Clock::time_point now,
                              Clock::time_point earliest) {
    auto path = event.lexically_normal().lexically_relative(directory_);
    if (path.empty() || path.is_absolute() || *path.begin() == "..")
      return earliest;
    if (!path.has_filename())
      path = path.parent_path();
    auto cutoff =
        report_existing ? fs::file_time_type::min() : fs::file_time_type::max();
    if (path.empty() || path == ".")
      return refresh(".", root_.fd(), true, cutoff, now, earliest);

    int parent = root_.fd();
    std::unique_ptr<Directory> current;
    std::string base = ".";
    bool visible = true;
    for (auto part = path.begin(); part != path.end(); ++part) {
      const std::string leaf = part->string(), name = base + "/" + leaf;
      bool last = std::next(part) == path.end();
      struct stat st {};
      if (fstatat(parent, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
        if (!gone(errno))
          io_error(name);
        st = {};
      }
      bool dir = S_ISDIR(st.st_mode);

      // Refresh rule files before processing this file like any other event.
      bool changed_rules =
          last && std::find(ignore_files_.begin(), ignore_files_.end(), leaf) !=
                      ignore_files_.end();
      if (changed_rules)
        load(base, parent);
      bool eligible = visible && admitted(name, dir);
      auto latest = earliest;
      if (last || !dir) {
        if (S_ISREG(st.st_mode) && (eligible || tracked(name))) {
          files_.insert(name);
          latest = schedule(name, now, earliest);
        } else if (files_.erase(name)) {
          removed_.insert(name);
          latest = schedule(name, now, earliest);
        }
        if (!dir && (tracked_below(name) || rules_.contains(name))) {
          latest =
              std::max(latest, refresh(name, -1, false, cutoff, now, earliest));
          rules_.erase(name);
          auto it = rules_.lower_bound(name + "/");
          while (it != rules_.end() && it->first.starts_with(name + "/"))
            it = rules_.erase(it);
        }
      }
      if (dir && (eligible || tracked_below(name))) {
        auto child = std::make_unique<Directory>(parent, leaf.c_str());
        if (!child->get()) {
          if (!gone(errno))
            io_error(name);
          return latest;
        }
        if (last) {
          latest = std::max(latest, refresh(name, child->fd(), eligible, cutoff,
                                            now, earliest));
        } else {
          if (eligible && !rules_.contains(name))
            load(name, child->fd());
          parent = child->fd();
          current = std::move(child);
          base = name;
          visible = eligible;
          continue;
        }
      }
      if (changed_rules)
        latest =
            std::max(latest, refresh(base, parent, visible,
                                     fs::file_time_type::max(), now, earliest));
      return latest;
    }
    return earliest;
  }

  void handleFileAction(efsw::WatchID, const std::string &directory,
                        const std::string &filename, efsw::Action action,
                        const std::string &old_filename) override {
    std::lock_guard lock(mutex_);
    if (stopped_)
      return;
    try {
      auto now = Clock::now();
      auto deadline = reconcile(fs::path(directory) / filename,
                                action != efsw::Actions::Modified, now, now);
      if (action == efsw::Actions::Moved && !old_filename.empty())
        reconcile(fs::path(directory) / old_filename, false, now, deadline);
    } catch (const std::system_error &e) {
      std::fprintf(stderr, "Monitor: %s\n", e.what());
    }
  }
  void handleMissedFileActions(efsw::WatchID,
                               const std::string &directory) override {
    handleFileAction(0, directory, "", efsw::Actions::Add, "");
  }

  Clock::time_point schedule(const std::string &filename, Clock::time_point now,
                             Clock::time_point earliest) {
    if (queued_.contains(filename))
      return now;
    auto pending = pending_.find(filename);
    if (pending == pending_.end()) {
      // All paths expanded from one callback share the same timestamp.
      if (now != last_purge_) {
        std::erase_if(bounce_, [now](const auto &entry) {
          return now - entry.second.enqueued >= history_window;
        });
        last_purge_ = now;
      }
      auto last = bounce_.find(filename);
      auto delay = last == bounce_.end()
                       ? initial_delay
                       : std::min(last->second.delay * 2, maximum_delay);
      pending = pending_.emplace(filename, Pending{delay, now, 0}).first;
    }
    pending->second.deadline = std::max(
        {pending->second.deadline, now + pending->second.delay, earliest});
    pending->second.order = order_++;
    if (pending->second.deadline < wake_at_)
      changed_.notify_one();
    return pending->second.deadline;
  }

  void run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopped_) {
      const auto now = Clock::now();
      wake_at_ = Clock::time_point::max();
      std::vector<decltype(pending_)::iterator> due;
      for (auto item = pending_.begin(); item != pending_.end(); ++item) {
        if (item->second.deadline <= now)
          due.push_back(item);
        else
          wake_at_ = std::min(wake_at_, item->second.deadline);
      }
      std::sort(due.begin(), due.end(), [](auto left, auto right) {
        const auto &a = left->second;
        const auto &b = right->second;
        return std::tie(a.deadline, a.order) < std::tie(b.deadline, b.order);
      });
      for (auto item : due) {
        const auto &[path, pending] = *item;
        if (queued_.insert(path).second) {
          queue_.push_back(path);
          bounce_.insert_or_assign(path, Bounce{pending.delay, Clock::now()});
          ready_.notify_one();
        }
        pending_.erase(item);
      }
      if (wake_at_ == Clock::time_point::max())
        changed_.wait(lock);
      else
        changed_.wait_until(lock, wake_at_);
    }
  }

  const fs::path directory_;
  Directory root_;
  Ignore direct_;
  const std::vector<std::string> ignore_files_;
  std::map<std::string, std::vector<Ignore>> rules_;
  std::mutex mutex_;
  std::condition_variable changed_, ready_;
  std::set<std::string> files_;
  // Preserve tracking across a remove/recreate coalesced into one sync.
  std::set<std::string> removed_;
  std::deque<std::string> queue_;
  std::unordered_set<std::string> queued_;
  std::unordered_map<std::string, Pending> pending_;
  std::unordered_map<std::string, Bounce> bounce_;
  Clock::time_point last_purge_ = Clock::time_point::min();
  Clock::time_point wake_at_ = Clock::time_point::min();
  std::uint64_t order_ = 0;
  bool stopped_ = false;
  std::once_flag stop_once_;
  std::thread worker_;
  std::unique_ptr<efsw::FileWatcher> watcher_;
};

std::shared_ptr<Monitor>
Monitor::make(const std::string &directory,
              const std::vector<std::string> &tracked,
              const std::vector<std::string> &patterns,
              const std::vector<std::string> &ignore_files,
              fs::file_time_type cutoff, std::string *error) {
  try {
    fs::path path(directory);
    while (path.has_relative_path() &&
           (!path.has_filename() || path.filename() == "."))
      path = path.parent_path();
    if (path.empty() && !directory.empty())
      path = ".";
    if (!fs::is_directory(fs::symlink_status(path)))
      throw std::invalid_argument("Expected a directory");
    auto monitor = std::shared_ptr<Monitor>(new Monitor());
    monitor->impl_ = std::make_unique<Impl>(fs::canonical(path), tracked,
                                            patterns, ignore_files);
    monitor->impl_->start(cutoff);
    return monitor;
  } catch (const std::exception &e) {
    if (error)
      *error = "Cannot monitor " + directory + ": " + e.what();
    return nullptr;
  }
}

Monitor::Monitor() = default;
Monitor::~Monitor() = default;
std::string Monitor::first() { return impl_->first(); }
std::string Monitor::pop() { return impl_->pop(); }
void Monitor::stop() { impl_->stop(); }

} // namespace cottontail
