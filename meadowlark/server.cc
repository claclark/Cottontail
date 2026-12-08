#include "meadowlark/server.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <signal.h>
#include <sys/syscall.h>
#include <wordexp.h>
#endif

#include "meadowlark/meadow.h"
#include "meadowlark/meadowlark.h"
#include "meadowlark/ranking_cache.h"
#include "meadowlark/remote_protocol.h"
#include "meadowlark/server_activity.h"
#include "monitor/monitor.h"
#include "src/core.h"
#include "src/dna.h"
#include "src/recipe.h"
#include "src/warren.h"
#include "src/wlock.h"

namespace cottontail {
namespace meadowlark {
namespace {

using namespace remote_protocol;

class Descriptor {
public:
  explicit Descriptor(int fd) : fd_(fd) {}
  ~Descriptor() {
    if (fd_ >= 0)
      close(fd_);
  }
  int get() const { return fd_; }
  Descriptor(const Descriptor &) = delete;
  Descriptor &operator=(const Descriptor &) = delete;

private:
  int fd_;
};

bool ensure_output_stream(int fd, std::string *error) {
  if (fcntl(fd, F_GETFD) >= 0)
    return true;
  int placeholder = open("/dev/null", O_WRONLY);
  if (placeholder == fd)
    return true;
  Descriptor output(placeholder);
  if (output.get() >= 0 && dup2(output.get(), fd) >= 0)
    return true;
  safe_error(error) = "Cannot reserve a server output descriptor: " +
                      std::string(std::strerror(errno));
  return false;
}

bool redirect_log(const std::string &filename, std::string *error) {
  Descriptor logfile(open(filename.c_str(),
                          O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW |
                              O_NONBLOCK | O_CLOEXEC,
                          0666));
  struct stat status;
  if (logfile.get() < 0 || fstat(logfile.get(), &status) != 0 ||
      !S_ISREG(status.st_mode)) {
    safe_error(error) = "Cannot open Meadowlark log: " + filename;
    return false;
  }
  if (dup2(logfile.get(), STDOUT_FILENO) < 0 ||
      dup2(logfile.get(), STDERR_FILENO) < 0) {
    safe_error(error) = "Cannot redirect Meadowlark output: " +
                        std::string(std::strerror(errno));
    return false;
  }
  return true;
}

bool remove_stale_socket(const std::string &path, std::string *error) {
  struct stat status;
  if (lstat(path.c_str(), &status) == 0) {
    if (!S_ISSOCK(status.st_mode)) {
      safe_error(error) = "Meadowlark socket path is not a socket: " + path;
      return false;
    }
    if (unlink(path.c_str()) == 0)
      return true;
  }
  if (errno == ENOENT)
    return true;
  safe_error(error) = "Cannot clear Meadowlark socket path: " + path + ": " +
                      std::strerror(errno);
  return false;
}

ssize_t receive(int fd, char *buffer, size_t size) {
  ssize_t count;
  do {
    count = recv(fd, buffer, size, 0);
  } while (count < 0 && errno == EINTR);
  return count;
}

json result(json value) { return {{"response", std::move(value)}}; }

json failure(const std::string &error) { return {{"error", error}}; }

json outcome(bool success, const std::string &error) {
  return success ? result(true)
                 : failure(error.empty() ? "Warren operation failed" : error);
}

json ranking_result(const std::vector<RankingResult> &ranking) {
  json hits = json::array();
  for (const auto &hit : ranking)
    hits.push_back({{"p", std::to_string(hit.p())},
                    {"q", std::to_string(hit.q())},
                    {"container_p", std::to_string(hit.container_p())},
                    {"container_q", std::to_string(hit.container_q())},
                    {"score", std::to_string(fval2addr(hit.score()))}});
  return result(std::move(hits));
}

class Session {
public:
  explicit Session(std::shared_ptr<Warren> warren) : warren_(std::move(warren)) {}
  ~Session() { close(); }

  void close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (warren_ == nullptr)
      return;
    warren_->abort();
    hoppers_.clear();
    ranking_.clear();
    warren_->end();
    warren_.reset();
  }

  std::shared_ptr<Warren> clone(std::string *error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (warren_ != nullptr)
      return warren_->clone(error);
    safe_error(error) = "Source Meadowlark session is closed";
    return nullptr;
  }

  json dispatch(const json &request, std::mutex &major_update) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto component = string_field(request, "component");
    auto method = string_field(request, "method");
    if (component == nullptr || method == nullptr)
      return failure("Expected component and method");
    if (*component == "warren")
      return warren_request(*method, request);
    if (*component == "meadow")
      return meadow_request(*method, request, major_update);
    if (*component == "featurizer")
      return featurizer_request(*method, request);
    if (*component == "hopper")
      return hopper_request(*method, request);
    if (*component == "idx" || *component == "txt") {
      if (!warren_->started())
        return failure("Warren has not been started");
      return *component == "idx" ? idx_request(*method, request)
                                  : txt_request(*method, request);
    }
    if (*component == "appender" || *component == "annotator")
      return write_request(*component, *method, request);
    return failure("Unknown component");
  }

private:
  json meadow_request(const std::string &method, const json &request,
                      std::mutex &major_update) {
    std::string error;
    auto meadow = Meadow::make(warren_, &error);
    if (!meadow)
      return failure(error);
    if (method == "ssr") {
      auto query = string_field(request, "query");
      auto container = string_field(request, "container");
      auto depth = request.find("depth");
      if (!query || !container)
        return failure("Expected an SSR query and container");
      if (depth == request.end() || !depth->is_number_unsigned() ||
          depth->get<uint64_t>() > std::numeric_limits<size_t>::max())
        return failure("Invalid SSR depth");
      return ranking_result(meadow->ssr(*query, *container, depth->get<size_t>()));
    }
    auto tag = string_field(request, "tag");
    if (!tag)
      return failure("Expected a Meadowlark tag");
    if (method == "tag") {
      auto value = string_field(request, "json");
      if (!value)
        return failure("Expected JSON text");
      return outcome(meadow->tag(*tag, *value, &error), error);
    }
    auto query = string_field(request, "query");
    if (!query)
      return failure("Expected a Meadowlark query");
    if (method == "rank") {
      auto pipeline = string_field(request, "pipeline");
      if (!pipeline)
        return failure("Expected a ranking pipeline");
      auto ranking = ranking_.rank(warren_, *query, *tag, *pipeline, &error);
      if (!error.empty())
        return failure(error);
      return ranking_result(ranking);
    }
    if (method == "forage") {
      auto parameters = request.find("parameters");
      if (parameters != request.end() && !parameters->is_object())
        return failure("Expected a parameter map");
      auto name = string_field(request, "name");
      auto files = request.find("filenames");
      if (!name || files == request.end() || !files->is_array())
        return failure("Expected a forager name and an array of filenames");
      std::vector<std::string> filenames;
      for (const auto &file : *files) {
        if (!file.is_string())
          return failure("Expected a filename string");
        filenames.push_back(file.get<std::string>());
      }
      size_t threads = 0;
      if (auto count = request.find("threads"); count != request.end()) {
        if (!count->is_number_unsigned() ||
            count->get<uint64_t>() > std::numeric_limits<size_t>::max())
          return failure("Invalid forager thread count");
        threads = count->get<size_t>();
      }
      std::lock_guard lock(major_update);
      if (parameters == request.end())
        return outcome(meadow->forage(filenames, *query, *name, *tag, &error,
                                      threads), error);
      std::map<std::string, std::string> options;
      for (const auto &[key, value] : parameters->items()) {
        if (!value.is_string())
          return failure("Expected a string forager parameter: " + key);
        options[key] = value.get<std::string>();
      }
      return outcome(meadow->forage(filenames, *query, *name, *tag, options,
                                    &error, threads), error);
    }
    return failure("Unknown Meadow method");
  }

  json add_hopper(std::unique_ptr<Hopper> hopper, const std::string &error) {
    if (hopper == nullptr)
      return outcome(false, error);
    std::string handle = std::to_string(next_hopper_++);
    hoppers_.emplace(handle, std::move(hopper));
    return {{"hopper", handle}};
  }

  json warren_request(const std::string &method, const json &request) {
    if (method == "started")
      return result(warren_->started());
    if (method == "start") {
      if (warren_->started())
        return failure("Warren is already started");
      warren_->start();
      return result(true);
    }
    if (method == "end") {
      ranking_.clear();
      warren_->end();
      return result(true);
    }
    std::string error;
    if (method == "hopper_from_gcl") {
      auto query = string_field(request, "query");
      if (query == nullptr)
        return failure("Expected a GCL query");
      if (!warren_->started())
        return failure("Warren has not been started");
      return add_hopper(warren_->hopper_from_gcl(*query, &error), error);
    }
    if (method == "transaction")
      return outcome(warren_->transaction(&error), error);
    if (method == "ready") {
      if (!warren_->transacting())
        return failure("Warren has no open transaction");
      readied_ = true;
      vote_ = warren_->ready(&error);
      return outcome(vote_, error);
    }
    if (method == "commit") {
      if (!warren_->transacting() || !vote_)
        return failure("Commit requires a successful ready");
      warren_->commit();
    } else if (method == "abort") {
      warren_->abort();
    } else {
      return failure("Unknown Warren method");
    }
    readied_ = vote_ = false;
    return result(true);
  }

  json featurizer_request(const std::string &method, const json &request) {
    auto featurizer = warren_->featurizer();
    if (featurizer == nullptr)
      return failure("Warren has no featurizer");
    if (method == "name")
      return result(featurizer->name());
    if (method == "recipe")
      return result(featurizer->recipe());
    if (method == "featurize") {
      auto label = string_field(request, "label");
      if (label == nullptr)
        return failure("Expected a feature label");
      return result(std::to_string(featurizer->featurize(*label)));
    }
    if (method == "translate") {
      addr feature;
      if (!addr_field(request, "feature", &feature))
        return failure("Expected a feature address");
      return result(featurizer->translate(feature));
    }
    return failure("Unknown featurizer method");
  }

  json idx_request(const std::string &method, const json &request) {
    auto idx = warren_->idx();
    if (idx == nullptr)
      return failure("Warren has no index");
    if (method == "vocab")
      return result(std::to_string(idx->vocab()));
    addr feature;
    if (!addr_field(request, "feature", &feature))
      return failure("Expected a feature address");
    if (method == "hopper")
      return add_hopper(idx->hopper(feature), "Could not create index hopper");
    if (method == "count")
      return result(std::to_string(idx->count(feature)));
    return failure("Unknown index method");
  }

  json txt_request(const std::string &method, const json &request) {
    auto txt = warren_->txt();
    if (txt == nullptr)
      return failure("Warren has no text");
    if (method == "tokens")
      return result(std::to_string(txt->tokens()));
    addr p, q;
    if (method == "range")
      return result(txt->range(&p, &q) ? interval(p, q) : json());
    if (method == "translate") {
      if (!addr_field(request, "p", &p) || !addr_field(request, "q", &q))
        return failure("Expected p and q addresses");
      return result(txt->translate(p, q));
    }
    return failure("Unknown text method");
  }

  json write_request(const std::string &component, const std::string &method,
                     const json &request) {
    if (!warren_->transacting() || readied_)
      return failure("Write requires an open transaction before ready");
    std::string error;
    addr p, q;
    if (component == "appender") {
      if (method != "append")
        return failure("Unknown appender method");
      auto text = string_field(request, "text");
      auto appender = warren_->appender();
      if (text == nullptr || appender == nullptr)
        return failure("Append requires text and a writable Warren");
      if (!appender->append(*text, &p, &q, &error))
        return outcome(false, error);
      return result(interval(p, q));
    }
    auto annotator = warren_->annotator();
    if (annotator == nullptr)
      return failure("Warren has no annotator");
    if (!addr_field(request, "p", &p) || !addr_field(request, "q", &q) ||
        p < 0 || p > q || q == maxfinity)
      return failure("Expected an interval of token addresses");
    if (method == "erase")
      return outcome(annotator->erase(p, q, &error), error);
    if (method == "annotate") {
      addr feature, value = 0;
      if (!addr_field(request, "feature", &feature) ||
          (request.contains("v") && !addr_field(request, "v", &value)))
        return failure("Expected a feature and optional annotation value");
      return outcome(annotator->annotate(feature, p, q, value, &error), error);
    }
    return failure("Unknown annotator method");
  }

  json hopper_request(const std::string &method, const json &request) {
    auto handle = string_field(request, "hopper");
    if (method == "complete") {
      if (handle != nullptr)
        hoppers_.erase(*handle);
      return {};
    }
    addr k;
    if (handle == nullptr || !addr_field(request, "k", &k))
      return failure("Expected a hopper handle and a seek address");
    auto entry = hoppers_.find(*handle);
    Hopper &hopper = entry == hoppers_.end() ? empty_ : *entry->second;
    if (method == "L")
      return result(std::to_string(hopper.L(k)));
    if (method == "R")
      return result(std::to_string(hopper.R(k)));
    addr p, q;
    fval value;
    if (method == "tau")
      hopper.tau(k, &p, &q, &value);
    else if (method == "rho")
      hopper.rho(k, &p, &q, &value);
    else if (method == "uat")
      hopper.uat(k, &p, &q, &value);
    else if (method == "ohr")
      hopper.ohr(k, &p, &q, &value);
    else
      return failure("Unknown hopper method");
    return result(interval(p, q, fval2addr(value)));
  }

  std::mutex mutex_;
  std::shared_ptr<Warren> warren_;
  std::map<std::string, std::unique_ptr<Hopper>> hoppers_;
  size_t next_hopper_ = 1;
  EmptyHopper empty_;
  RankingCache ranking_;
  bool readied_ = false;
  bool vote_ = false;
};

class Sessions {
public:
  std::string add(const std::shared_ptr<Session> &session) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string id;
    do {
      id = std::to_string(random_());
      for (int i = 0; i < 3; i++)
        id += "-" + std::to_string(random_());
    } while (!sessions_.emplace(id, session).second);
    return id;
  }

  std::shared_ptr<Session> find(const std::string &id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto entry = sessions_.find(id);
    return entry == sessions_.end() ? nullptr : entry->second.lock();
  }

  void remove(const std::string &id) {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(id);
  }

private:
  std::mutex mutex_;
  std::random_device random_;
  std::map<std::string, std::weak_ptr<Session>> sessions_;
};

struct Activation {
  std::shared_ptr<Warren> warren;
  std::string error;
};

void serve_rpc(std::unique_ptr<Socket> client,
               std::shared_future<Activation> activation,
               std::shared_ptr<const json> hello,
               std::shared_ptr<Sessions> sessions, std::mutex &major_update) {
  std::shared_ptr<Session> session;
  std::string session_id;
  try {
    char first;
    json request;
    if (!client->configure() || receive(client->fd(), &first, 1) != 1 ||
        first != '\0' || !client->read(&request) || !greeting(request))
      return;
    std::shared_ptr<Warren> warren;
    std::string error;
    if (request.contains("clone_of")) {
      auto source_id = string_field(request, "clone_of");
      if (source_id == nullptr || source_id->empty()) {
        client->write(failure("Expected a source Meadowlark session ID"));
        return;
      }
      auto source = sessions->find(*source_id);
      if (source == nullptr) {
        client->write(failure("Source Meadowlark session is unavailable"));
        return;
      }
      warren = source->clone(&error);
    } else {
      const auto &original = activation.get().warren;
      if (original == nullptr)
        return;
      warren = original->clone(&error);
    }
    if (warren == nullptr) {
      client->write(failure(error.empty() ? "Cannot clone Meadowlark Warren"
                                          : error));
      return;
    }
    json greeting_reply = *hello;
    greeting_reply["started"] = warren->started();
    session = std::make_shared<Session>(std::move(warren));
    session_id = sessions->add(session);
    greeting_reply["session"] = session_id;
    if (client->write(greeting_reply) && client->timeout(0)) {
      while (client->read(&request)) {
        json reply = session->dispatch(request, major_update);
        if (reply.is_null())
          continue;
        try {
          if (!client->write(reply))
            break;
        } catch (const json::type_error &) {
          if (!client->write(failure("Response contains invalid UTF-8")))
            break;
        }
      }
    }
  } catch (const std::exception &exception) {
    std::cerr << "Meadowlark session failed: " << exception.what() << '\n';
  }
  if (!session_id.empty())
    sessions->remove(session_id);
  if (session != nullptr)
    session->close();
}

bool workspace_stat(const std::string &filename, struct stat *status,
                    std::string *error) {
  // A queued file or one of its parent directories may have become a symlink.
  std::filesystem::path path;
  for (const auto &part : std::filesystem::path(filename)) {
    path /= part;
    if (lstat(path.c_str(), status) != 0) {
      if (errno == ENOENT || errno == ENOTDIR) {
        *status = {};
        return true;
      }
      safe_error(error) = std::strerror(errno);
      return false;
    }
    if (S_ISLNK(status->st_mode))
      break;
  }
  return true;
}

bool sync_file(std::shared_ptr<Warren> warren, const std::string &filename,
               std::string *error) {
  struct stat status;
  if (!workspace_stat(filename, &status, error))
    return false;
  if (!S_ISREG(status.st_mode))
    return erase(warren, filename, error);

  switch (classify(filename, error)) {
  case InputType::TEXT:
    return append_text(warren, filename, error);
  case InputType::CODE:
    return append_code(warren, filename, error);
  case InputType::JSONL:
    return append_jsonl(warren, filename, error, 0, false);
  case InputType::JSON:
    return append_json(warren, filename, error);
  case InputType::TSV:
    return append_tsv(warren, filename, error);
  case InputType::NONE:
    return false;
  }
  return false;
}

void monitor_files(std::stop_token stop, std::shared_ptr<Monitor> monitor,
                   std::shared_ptr<Warren> warren, ServerActivity &activity,
                   std::vector<std::string> changed, std::mutex &major_update) {
  std::stop_callback wake(stop, [&] { monitor->stop(); });
  auto next = changed.begin();
  auto next_path = [&] {
    return next == changed.end() ? monitor->pop() : std::move(*next++);
  };
  while (!stop.stop_requested()) {
    auto path = next_path();
    if (path.empty())
      break;
    std::lock_guard lock(major_update);
    while (!stop.stop_requested()) {
      if (!activity.begin_sync())
        return;
      std::string error;
      if (!sync_file(warren, path, &error))
        std::cerr << "Meadowlark monitor: " << path << ": " << error << '\n';
      activity.end_sync();
      // This worker is the sole consumer. Only pop under the lock for ready work.
      if (next == changed.end() && monitor->first().empty())
        break;
      path = next_path();
    }
  }
}

std::shared_ptr<Monitor> workspace_monitor(std::shared_ptr<Warren> writer,
                                           const std::filesystem::path &burrow,
                                           std::vector<std::string> *changed,
                                           std::string *error) {
  FileInventory inventory;
  if (!is_meadow(writer, error) || !meadow_inventory(writer, &inventory, error))
    return nullptr;
  // Only workspace-relative features belong to the monitor.
  auto index_dir = burrow.filename();
  std::vector<std::string> tracked;
  for (const auto &[name, interval] : inventory) {
    auto path = std::filesystem::path(name).lexically_normal();
    if (!path.empty() && name == "./" + path.generic_string() &&
        *path.begin() != ".." && *path.begin() != index_dir &&
        std::find(path.begin(), path.end(), ".git") == path.end())
      tracked.push_back(name);
  }
  std::string exclude = "/";
  for (char c : burrow.filename().string()) {
    if (std::string_view("\\*?[").find(c) != std::string_view::npos)
      exclude += '\\';
    exclude += c;
  }
  exclude += '/';
  // Watch for live changes before checking tracked files. Monitor queues new
  // and missing paths during its initial walk; Meadowlark checks replacements.
  auto monitor = Monitor::make(burrow.parent_path().string(), tracked,
                               {exclude, ".git"}, {".gitignore", ".ignore"},
                               std::filesystem::file_time_type::max(), error);
  if (!monitor)
    return nullptr;
  FileFreshness freshness(writer);
  for (const auto &name : tracked) {
    auto [p, q] = inventory.at(name);
    auto stored = freshness.at(p, q);
    if (!stored)
      continue;
    struct stat status;
    if (!workspace_stat(name, &status, error))
      return nullptr;
    if (S_ISREG(status.st_mode) && stored->needs_replacement(status))
      changed->push_back(name);
  }
  return monitor;
}

bool serve(int listener, std::shared_ptr<WLock> wlock,
           const std::filesystem::path &burrow, bool monitor_filesystem,
           std::string *error) {
  using namespace std::chrono_literals;
  std::string dna;
  if (!read_dna(wlock->working(), &dna, error))
    return false;
  auto hello = std::make_shared<const json>(
      json{{"protocol", protocol}, {"version", version}, {"dna", std::move(dna)}});
  auto sessions = std::make_shared<Sessions>();
  auto activity = std::make_shared<ServerActivity>();
  auto major_update = std::make_shared<std::mutex>();
  auto activation = std::async(std::launch::async, [wlock]() {
    Activation result;
    result.warren = Warren::local(wlock, &result.error);
    return result;
  }).share();
  std::shared_ptr<Monitor> monitor;
  std::jthread worker;
  std::shared_ptr<Warren> warren;
  for (;;) {
    if (warren == nullptr &&
        (monitor_filesystem || activation.wait_for(0ms) == std::future_status::ready)) {
      const Activation &result = activation.get();
      if (result.warren == nullptr) {
        safe_set(error) = result.error;
        return false;
      }
      warren = result.warren;
      if (monitor_filesystem) {
        auto writer = warren->clone(error);
        if (writer == nullptr)
          return false;
        std::vector<std::string> changed;
        writer->start();
        monitor = workspace_monitor(writer, burrow, &changed, error);
        writer->end();
        if (!monitor)
          return false;
        worker = std::jthread(monitor_files, monitor, writer,
                              std::ref(*activity), std::move(changed),
                              std::ref(*major_update));
      }
      std::cerr << "Meadowlark Warren ready\n";
    }
    pollfd event{listener, POLLIN, 0};
    int ready = poll(&event, 1, warren == nullptr ? 250 : 1000);
    if (ready == 0) {
      if (warren &&
          activity->stop_if_idle(*warren, ServerActivity::Clock::now())) {
        std::cerr << "Meadowlark server exiting after five idle minutes\n";
        return true;
      }
      continue;
    }
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready < 0 || !(event.revents & POLLIN)) {
      safe_error(error) = "Meadowlark listener failed";
      return false;
    }
    std::unique_ptr<Socket> client(new Socket(accept(listener, nullptr, nullptr)));
    if (client->fd() < 0) {
      if (errno == EINTR || errno == ECONNABORTED)
        continue;
      safe_error(error) = "Cannot accept Meadowlark connection: " +
                          std::string(std::strerror(errno));
      return false;
    }
    activity->connected();
    std::thread([client = std::move(client), activation, hello, sessions,
                 activity, major_update]() mutable {
      serve_rpc(std::move(client), activation, hello, sessions, *major_update);
      activity->disconnected();
    }).detach();
  }
}

std::string absolute_path(const std::filesystem::path &path,
                          std::string *error) {
  std::error_code failure;
  auto absolute = std::filesystem::absolute(path, failure);
  if (failure) {
    safe_error(error) = "Cannot make path absolute: " + path.string() + ": " +
                        failure.message();
    return "";
  }
  return absolute.string();
}

bool executable_file(const std::filesystem::path &path) {
  struct stat status;
  return stat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
         access(path.c_str(), X_OK) == 0;
}

std::string shell_quote(const std::string &argument) {
  std::string quoted = "'";
  for (char ch : argument) {
    if (ch == '\'')
      quoted += "'\\''";
    else
      quoted += ch;
  }
  return quoted + "'";
}

} // namespace

std::string server_path(const std::string &executable, std::string *error) {
  if (executable.find('/') != std::string::npos) {
    if (executable_file(executable))
      return absolute_path(executable, error);
    safe_error(error) = "Not an executable file: " + executable;
    return "";
  }
  if (const char *path = std::getenv("PATH")) {
    std::string_view entries(path);
    for (;;) {
      size_t end = entries.find(':');
      auto candidate = std::filesystem::path(entries.substr(0, end)) / executable;
      if (executable_file(candidate))
        return absolute_path(candidate, error);
      if (end == std::string_view::npos)
        break;
      entries.remove_prefix(end + 1);
    }
  }
  safe_error(error) = "Cannot find executable on PATH: " + executable;
  return "";
}

bool manage(const std::string &directory, const std::string &executable,
            std::string *error) {
  auto path = server_path(executable.empty() ? "meadowlark" : executable, error);
  if (path.empty())
    return false;
  std::error_code failure;
  std::filesystem::create_directories(directory, failure);
  if (failure) {
    safe_error(error) = "Cannot create workspace: " + directory + ": " +
                        failure.message();
    return false;
  }
  std::string meadow =
      (std::filesystem::path(directory) / MANAGED_MEADOW_NAME).string();
  // Reserve the name. Ordinary meadow creation also accepts an empty directory.
  if (mkdir(meadow.c_str(), 0777) != 0) {
    safe_error(error) = "Cannot create managed meadow: " + meadow + ": " +
                        std::strerror(errno);
    return false;
  }
  if (create_meadow(meadow, error) == nullptr)
    return false;
  if (!config(meadow, path, {"--monitor"}, error))
    return false;
  return open_meadow(meadow, error) != nullptr;
}

bool config(const std::string &meadow, const std::string &executable,
            std::string *error) {
  return config(meadow, executable, {}, error);
}

bool config(const std::string &meadow, const std::string &executable,
            const std::vector<std::string> &arguments, std::string *error) {
  std::string directory = absolute_path(meadow.empty() ? DEFAULT_MEADOW : meadow,
                                        error);
  if (directory.empty())
    return false;
  std::string path = executable.empty() ? server_path("meadowlark", error)
                                        : absolute_path(executable, error);
  if (path.empty())
    return false;
  if (!executable_file(path)) {
    safe_error(error) = "Not an executable file: " + path;
    return false;
  }
  auto wlock = WLock::obtain(directory, error);
  if (wlock == nullptr)
    return false;
  if (wlock->name() == "simple") {
    safe_error(error) = "Cannot configure a server for a legacy Simple burrow";
    return false;
  }
  std::string dna;
  std::map<std::string, std::string> parameters;
  if (!read_dna(wlock->working(), &dna, error) ||
      !cook(dna, &parameters, error))
    return false;
  std::string command =
      shell_quote(path) + " --meadow " + shell_quote(directory) + " --server";
  for (const auto &argument : arguments)
    command += " " + shell_quote(argument);
  const std::map<std::string, std::string> settings = {
      {"active", "yes"}, {"command", command}};
  parameters["server"] = freeze(settings);
  std::string updated = freeze(parameters);
  // read_dna joins lines with spaces. Validate the same representation here.
  std::string readback = updated;
  std::replace(readback.begin(), readback.end(), '\n', ' ');
  std::map<std::string, std::string> parsed, parsed_settings;
  if (!cook(readback, &parsed) || !parsed.contains("server") ||
      !cook(parsed.at("server"), &parsed_settings) || parsed_settings != settings) {
    safe_error(error) = "Cannot represent the server command in Meadowlark DNA";
    return false;
  }
  parameters.erase("server");
  parsed.erase("server");
  if (freeze(parameters) != freeze(parsed)) {
    safe_error(error) = "Cannot preserve existing Meadowlark DNA settings";
    return false;
  }
  return write_dna(wlock->working(), updated, error);
}

bool check_server_owner(const std::string &dna, std::string *error) {
  struct stat status;
  if (stat(dna.c_str(), &status) != 0) {
    safe_error(error) = "Cannot inspect Meadowlark DNA: " + dna + ": " +
                        std::strerror(errno);
    return false;
  }
  if (status.st_uid != geteuid()) {
    safe_error(error) = "Meadowlark server must start as the owner of " + dna +
                        " (UID " + std::to_string(status.st_uid) + ")";
    return false;
  }
  return true;
}

bool server(const std::string &burrow, std::string *error, bool monitor) {
  // Keep the lock from taking a descriptor that log redirection replaces.
  if (!ensure_output_stream(STDOUT_FILENO, error) ||
      !ensure_output_stream(STDERR_FILENO, error))
    return false;
  std::error_code failure;
  auto directory = std::filesystem::canonical(
      burrow.empty() ? DEFAULT_BURROW : burrow, failure);
  if (failure) {
    safe_error(error) =
        "Cannot resolve burrow: " + burrow + ": " + failure.message();
    return false;
  }
  std::string lock_error;
  bool busy;
  auto wlock = WLock::obtain(directory.string(), &lock_error, &busy);
  if (wlock == nullptr) {
    if (busy)
      return true;
    safe_set(error) = lock_error;
    return false;
  }
  auto working = wlock->working();
  if (wlock->name() == "simple") {
    safe_error(error) = "Cannot serve a legacy Simple burrow";
    return false;
  }
  if (!check_server_owner(working->make_name(DNA_NAME), error) ||
      !redirect_log(working->make_name("meadowlark.log"), error))
    return false;
  std::filesystem::current_path(directory.parent_path(), failure);
  if (failure) {
    safe_error(error) = "Cannot enter burrow parent: " + failure.message();
    return false;
  }
  const std::time_t started_at = std::time(nullptr);
  std::tm utc{};
  if (gmtime_r(&started_at, &utc) != nullptr)
    std::cerr << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ") << ' ';
  std::cerr << "Meadowlark server starting\n";
  const std::string path = working->make_name(SERVER_SOCKET_NAME);
  sockaddr_un address;
  if (!local_address(path, &address, error))
    return false;
  const std::string url_file = working->make_name("meadowlark.url");
  if (unlink(url_file.c_str()) != 0 && errno != ENOENT) {
    safe_error(error) = "Cannot remove legacy Meadowlark URL: " + url_file +
                        ": " + std::strerror(errno);
    return false;
  }
  if (!remove_stale_socket(path, error))
    return false;
  Descriptor listener(socket(AF_UNIX, SOCK_STREAM, 0));
  if (listener.get() < 0 || fcntl(listener.get(), F_SETFD, FD_CLOEXEC) != 0 ||
      bind(listener.get(), reinterpret_cast<sockaddr *>(&address),
           sizeof(address)) != 0) {
    safe_error(error) = "Cannot bind Meadowlark socket: " + path + ": " +
                        std::strerror(errno);
    return false;
  }
  if (listen(listener.get(), SOMAXCONN) != 0) {
    safe_error(error) = "Cannot listen on Meadowlark socket: " + path + ": " +
                        std::strerror(errno);
    unlink(path.c_str());
    return false;
  }
  std::cerr << "Meadowlark server listening at " << path << "\n";
  bool success = false;
  try {
    success = serve(listener.get(), wlock, directory, monitor, error);
  } catch (const std::exception &exception) {
    safe_error(error) =
        "Meadowlark server failed: " + std::string(exception.what());
  }
  unlink(path.c_str());
  return success;
}

namespace {

#if defined(__linux__) && defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
bool local_owner(const std::string &directory, pid_t *pid, std::string *error) {
  std::string filename = directory + "/burrow.pid";
  Descriptor file(open(filename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW |
                                             O_NONBLOCK));
  struct stat status;
  if (file.get() < 0 || fstat(file.get(), &status) != 0 ||
      !S_ISREG(status.st_mode)) {
    safe_error(error) = "Cannot read Meadowlark lock owner: " + filename;
    return false;
  }
  char buffer[512];
  ssize_t count;
  do {
    count = read(file.get(), buffer, sizeof(buffer));
  } while (count < 0 && errno == EINTR);
  if (count <= 0 || count == static_cast<ssize_t>(sizeof(buffer))) {
    safe_error(error) = "Invalid Meadowlark lock owner: " + filename;
    return false;
  }
  std::string_view owner(buffer, count);
  if (owner.ends_with('\n'))
    owner.remove_suffix(1);
  size_t slash = owner.find('/');
  if (slash == std::string_view::npos) {
    safe_error(error) = "Invalid Meadowlark lock owner: " + filename;
    return false;
  }
  char hostname[256] = {};
  if (gethostname(hostname, sizeof(hostname) - 1) != 0 ||
      owner.substr(0, slash) != hostname) {
    safe_error(error) = "Meadowlark lock owner is not local: " +
                        std::string(owner);
    return false;
  }
  auto end = owner.data() + owner.size();
  auto result = std::from_chars(owner.data() + slash + 1, end, *pid);
  if (result.ec != std::errc() || result.ptr != end || *pid <= 0 ||
      *pid == getpid()) {
    safe_error(error) = "Invalid Meadowlark server PID: " + std::string(owner);
    return false;
  }
  return true;
}

bool matches_server_command(pid_t pid, const std::string &command) {
  wordexp_t words{};
  int status = wordexp(command.c_str(), &words, WRDE_NOCMD | WRDE_UNDEF);
  bool matches = status == 0 && words.we_wordc > 0;
  if (matches) {
    std::ifstream process("/proc/" + std::to_string(pid) + "/cmdline",
                          std::ios::binary);
    std::string argument;
    for (size_t i = 0; matches && i < words.we_wordc; i++)
      matches = std::getline(process, argument, '\0') &&
                argument == words.we_wordv[i];
    matches = matches && process.peek() == std::char_traits<char>::eof() &&
              !process.bad();
  }
  if (status == 0 || status == WRDE_NOSPACE)
    wordfree(&words);
  return matches;
}
#endif

bool terminate_server(const std::string &directory, std::string *error) {
#if defined(__linux__) && defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
  pid_t pid;
  if (!local_owner(directory, &pid, error))
    return false;
  // Keep the process identity stable between checking the command and signaling.
  Descriptor process(static_cast<int>(syscall(SYS_pidfd_open, pid, 0U)));
  if (process.get() < 0) {
    if (errno == ESRCH)
      return true;
    safe_error(error) = "Cannot identify Meadowlark server process: " +
                        std::string(std::strerror(errno));
    return false;
  }
  std::string dna;
  std::map<std::string, std::string> parameters, server;
  if (!read_dna(directory + "/" + DNA_NAME, &dna, error) ||
      !cook(dna, &parameters, error))
    return false;
  auto block = parameters.find("server");
  if (block != parameters.end() && !cook(block->second, &server, error))
    return false;
  auto command = server.find("command");
  if (command == server.end() || command->second.empty()) {
    safe_error(error) = "No configured Meadowlark server command for " + directory;
    return false;
  }
  if (!matches_server_command(pid, command->second)) {
    safe_error(error) = "Burrow lock owner does not match the Meadowlark server "
                        "command: PID " + std::to_string(pid);
    return false;
  }
  if (syscall(SYS_pidfd_send_signal, process.get(), SIGTERM, nullptr, 0U) == 0 ||
      errno == ESRCH)
    return true;
  safe_error(error) = "Cannot signal Meadowlark server: " +
                      std::string(std::strerror(errno));
#else
  safe_error(error) =
      "Cannot verify the Meadowlark server process on this platform";
#endif
  return false;
}

} // namespace

bool shutdown(const std::string &burrow, std::string *error) {
  const std::string &directory = burrow.empty() ? DEFAULT_BURROW : burrow;
  std::string lock_error;
  bool busy;
  if (auto wlock = WLock::obtain(directory, &lock_error, &busy)) {
    if (wlock->name() == "simple") {
      safe_error(error) = "Cannot verify shutdown of a legacy Simple burrow";
      return false;
    }
    return true;
  }
  if (!busy) {
    safe_set(error) = lock_error;
    return false;
  }

  std::string stop_error;
  bool stopping = terminate_server(directory, &stop_error);
  for (int retry = 0; retry <= (stopping ? 10 : 0); retry++) {
    if (retry > 0)
      std::this_thread::sleep_for(std::chrono::seconds(1));
    if (WLock::obtain(directory, &lock_error, &busy) != nullptr)
      return true;
    if (!busy) {
      safe_set(error) = lock_error;
      return false;
    }
  }
  if (stopping)
    safe_error(error) = "Meadowlark server did not release the burrow lock "
                        "within 10 seconds: " + directory;
  else
    safe_set(error) = stop_error;
  return false;
}

} // namespace meadowlark
} // namespace cottontail
