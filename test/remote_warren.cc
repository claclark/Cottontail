#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gtest/gtest.h"

#include "meadowlark/meadow.h"
#include "meadowlark/meadowlark.h"
#include "meadowlark/remote_protocol.h"
#include "meadowlark/server.h"
#include "meadowlark/server_activity.h"
#include "meadowlark/tf-idf_stats.h"
#include "src/dna.h"
#include "src/json.h"
#include "src/recipe.h"
#include "src/wlock.h"

namespace {

using cottontail::addr;
using cottontail::maxfinity;

bool create_server_meadow(const std::string &meadow, std::string *error) {
  auto warren = cottontail::meadowlark::create_meadow(meadow, error);
  std::string dna;
  std::map<std::string, std::string> parameters;
  if (warren == nullptr || !warren->set_parameter("container", ":", error) ||
      !warren->set_parameter("stemmer", "porter", error) ||
      !cottontail::read_dna(warren->working(), &dna, error) ||
      !cottontail::cook(dna, &parameters, error))
    return false;
  const std::map<std::string, std::string> server = {{"active", "yes"}};
  parameters["server"] = cottontail::freeze(server);
  return cottontail::write_dna(warren->working(),
                               cottontail::freeze(parameters), error);
}

class TestServer {
public:
  bool start(bool monitor = false) {
    // Bazel's TEST_TMPDIR can be longer than a Unix socket address.
    bool create = directory_.empty();
    if (create) {
      std::string directory = "/tmp/remote-warren-XXXXXX";
      if (mkdtemp(directory.data()) == nullptr)
        return false;
      directory_ = directory;
      meadow_ = directory_ + "/test.meadow";
    } else {
      // A previously terminated server leaves its socket until the next bind.
      std::filesystem::remove(socket_path());
    }
    child_ = fork();
    if (child_ == 0) {
      std::string error;
      if (!create || create_server_meadow(meadow_, &error)) {
        std::ofstream legacy(meadow_ + "/meadowlark.url");
        legacy << "http://127.0.0.1:12345/\n";
        legacy.close();
        if (!legacy)
          error = "Cannot write legacy Meadowlark URL";
        else if (cottontail::meadowlark::server(meadow_, &error, monitor))
          _exit(0);
      }
      std::fprintf(stderr, "%s\n", error.c_str());
      _exit(1);
    }
    return child_ > 0;
  }

  std::shared_ptr<cottontail::Warren> connect(std::string *error) {
    using namespace std::chrono_literals;
    auto deadline = std::chrono::steady_clock::now() + 5s;
    *error = "Server has not published an endpoint";
    do {
      if (std::filesystem::is_socket(socket_path()))
        return cottontail::meadowlark::open_meadow(meadow_, error);
      std::this_thread::sleep_for(20ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return nullptr;
  }

  const std::string &meadow() const { return meadow_; }

  std::string socket_path() const {
    return meadow_ + "/" + cottontail::meadowlark::SERVER_SOCKET_NAME;
  }

  void stop() {
    if (child_ > 0) {
      kill(child_, SIGTERM);
      while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {
      }
      child_ = -1;
    }
  }

  ~TestServer() {
    stop();
    if (!directory_.empty()) {
      std::error_code error;
      std::filesystem::remove_all(directory_, error);
    }
  }

private:
  pid_t child_ = -1;
  std::string directory_, meadow_;
};

using Seek = void (cottontail::Hopper::*)(addr, addr *, addr *, addr *);

void expect_seek(cottontail::Hopper &hopper, Seek seek, addr k, addr expected_p,
                 addr expected_q, addr expected_value) {
  addr p, q, value;
  (hopper.*seek)(k, &p, &q, &value);
  EXPECT_EQ(p, expected_p);
  EXPECT_EQ(q, expected_q);
  EXPECT_EQ(value, expected_value);
}

void check_wire_lifecycle(const std::string &path) {
  using cottontail::meadowlark::remote_protocol::local_address;
  using cottontail::meadowlark::remote_protocol::Socket;
  sockaddr_un address;
  ASSERT_TRUE(local_address(path, &address));
  auto connect = [&](Socket &socket) {
    return socket.fd() >= 0 && socket.configure() &&
           ::connect(socket.fd(), reinterpret_cast<sockaddr *>(&address),
                     sizeof(address)) == 0;
  };
  Socket invalid(::socket(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_TRUE(connect(invalid));
  Socket socket(::socket(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_TRUE(connect(socket));
  json reply;
  auto exchange = [&](const json &request) {
    return socket.write(request) && socket.read(&reply);
  };
  ASSERT_TRUE(socket.write_bytes(std::string_view("\0", 1)));
  ASSERT_TRUE(exchange({{"protocol", "meadowlark"}, {"version", 0}}));
  ASSERT_TRUE(reply.contains("session")) << reply;
  ASSERT_TRUE(invalid.write_bytes("G"));
  char byte;
  EXPECT_EQ(recv(invalid.fd(), &byte, 1, 0), 0);

  const json started = {{"component", "warren"}, {"method", "started"}};
  ASSERT_TRUE(exchange(started));
  EXPECT_EQ(reply, (json{{"response", false}}));
  ASSERT_TRUE(exchange({{"component", "meadow"}, {"method", "forage"},
                        {"query", ":"}, {"tag", ""}, {"name", "tf-idf"},
                        {"filenames", json::array({42})}}));
  EXPECT_TRUE(reply.contains("error")) << reply;
  ASSERT_TRUE(exchange({{"component", "warren"}, {"method", "start"}}));
  EXPECT_EQ(reply, (json{{"response", true}}));
  ASSERT_TRUE(exchange(started));
  EXPECT_EQ(reply, (json{{"response", true}}));

  ASSERT_TRUE(exchange({{"component", "warren"},
                        {"method", "hopper_from_gcl"},
                        {"query", "remote"}}));
  ASSERT_TRUE(reply.contains("hopper") && reply["hopper"].is_string()) << reply;
  std::string handle = reply["hopper"].get<std::string>();
  const json seek = {{"component", "hopper"},
                     {"method", "tau"},
                     {"hopper", handle},
                     {"k", "0"}};
  ASSERT_TRUE(exchange(seek));
  ASSERT_TRUE(reply.contains("response")) << reply;
  addr p;
  ASSERT_TRUE(cottontail::meadowlark::remote_protocol::addr_field(
      reply.at("response"), "p", &p));
  ASSERT_LT(p, maxfinity);

  ASSERT_TRUE(socket.write(
      {{"component", "hopper"}, {"method", "complete"}, {"hopper", handle}}));
  ASSERT_TRUE(exchange(seek));
  std::string infinity = std::to_string(maxfinity);
  EXPECT_EQ(reply, (json{{"response", {{"p", infinity}, {"q", infinity}}}}));
  ASSERT_TRUE(exchange({{"component", "warren"}, {"method", "end"}}));
  EXPECT_EQ(reply, (json{{"response", true}}));
  ASSERT_TRUE(exchange(started));
  EXPECT_EQ(reply, (json{{"response", false}}));
}

} // namespace

TEST(RemoteWarren, ServerIdlePolicy) {
  using namespace std::chrono_literals;
  using cottontail::meadowlark::ServerActivity;
  class TestWarren final : public cottontail::Warren {
  public:
    TestWarren() : Warren(nullptr, nullptr, nullptr, nullptr, nullptr) {}
    bool merging = false;
  private:
    bool consolidated_() final { return !merging; }
    bool get_parameter_(const std::string &, std::string *, std::string *) final {
      return false;
    }
    bool set_parameter_(const std::string &, const std::string &,
                        std::string *) final { return false; }
  } warren;

  ServerActivity activity;
  auto now = ServerActivity::Clock::now();
  EXPECT_FALSE(activity.stop_if_idle(warren, now));
  activity.connected();
  activity.connected();
  activity.disconnected();
  EXPECT_FALSE(activity.stop_if_idle(warren, now + 10min));
  activity.disconnected();
  EXPECT_FALSE(activity.stop_if_idle(warren, now + 4min));

  ASSERT_TRUE(activity.begin_sync());
  now = ServerActivity::Clock::now();
  EXPECT_FALSE(activity.stop_if_idle(warren, now + 10min));
  activity.end_sync();
  EXPECT_FALSE(activity.stop_if_idle(warren, now + 4min));
  warren.merging = true;
  EXPECT_FALSE(activity.stop_if_idle(warren, now + 5min));
  warren.merging = false;
  EXPECT_TRUE(activity.stop_if_idle(warren, now + 5min));
  EXPECT_FALSE(activity.begin_sync());
}

namespace {
void check_meadow_operations(std::shared_ptr<cottontail::Warren> warren) {
  using namespace cottontail;
  using namespace cottontail::meadowlark;
  std::string error;
  auto meadow = Meadow::make(warren, &error);
  ASSERT_NE(meadow, nullptr) << error;
  EXPECT_EQ(meadow->warren(), warren);
  ASSERT_TRUE(meadow->tag("note", R"({"text":"hello"})", &error)) << error;
  size_t i = 0;
  for (const auto &text : {"cobalt cobalt blue", "cobalt glass", "chalk",
                           "charcoal", "ochre"}) {
    std::string filename = "./sample-" + std::to_string(++i) + ".txt";
    ASSERT_TRUE(append_text(warren, filename, text, &error)) << error;
  }
  const std::vector<std::string> files = {"./sample-*.txt"};
  auto ssr_hits = meadow->ssr("cobalt", 1, &error);
  ASSERT_EQ(ssr_hits.size(), 1u) << error;
  EXPECT_FALSE(warren->started());
  warren->start();
  auto direct = ssr_ranking(warren, "cobalt", ":", 2);
  ASSERT_EQ(direct.size(), 2u);
  EXPECT_EQ(ssr_hits.front().p(), direct.front().p());
  EXPECT_EQ(ssr_hits.front().q(), direct.front().q());
  EXPECT_EQ(ssr_hits.front().container_p(), direct.front().container_p());
  EXPECT_EQ(ssr_hits.front().container_q(), direct.front().container_q());
  EXPECT_EQ(ssr_hits.front().score(), direct.front().score());
  EXPECT_TRUE(meadow->ssr("cobalt", "chalk", 2, &error).empty());
  EXPECT_TRUE(error.empty()) << error;
  EXPECT_TRUE(warren->started());
  EXPECT_EQ(warren->idx()->count(warren->featurizer()->featurize("#note")), 1);
  EXPECT_FALSE(meadow->forage(files, ":", "tf-idf", "paint", &error, 1));
  std::map<std::string, std::string> options = {{"container", "/."}};
  ASSERT_TRUE(meadow->forage(files, ":", "tf-idf", "paint", options, &error, 1))
      << error;
  EXPECT_TRUE(warren->started());
  error.clear();
  EXPECT_TRUE(meadow->rank("cobalt", "paint", "stem bm25", &error).empty());
  EXPECT_FALSE(error.empty()); // The snapshot predates the forager definition.
  warren->end();

  ASSERT_TRUE(meadow->forage(files, ":", "tf-idf", "paint", &error, 1)) << error;
  std::map<std::string, std::string> defaults;
  ASSERT_TRUE(meadow->forage({}, ":", "null", "empty", defaults, &error, 1))
      << error;
  error.clear();
  EXPECT_EQ(meadow->rank("cobalt", "paint", "stem bm25", &error).size(), 2u)
      << error;
  EXPECT_FALSE(warren->started());
  warren->start();
  auto stats = TfIdfStats::make("paint", warren, &error);
  ASSERT_NE(stats, nullptr) << error;
  const std::string pipeline = "bm25:depth=1 k1=0.75 b=0.25 stem bm25";
  const std::map<std::string, fval> parameters = {
      {"bm25:depth", 1}, {"k1", 0.75}, {"b", 0.25}};
  // Both query words reach the same Porter feature and contribute weight.
  const std::map<std::string, fval> weights = {{"porter:cobalt", 2.0}};
  auto expected = bm25_ranking(stats, weights, parameters);
  auto hits = meadow->rank("Cobalt cobalts", "paint", pipeline, &error);
  ASSERT_EQ(expected.size(), 1u);
  ASSERT_EQ(hits.size(), 1u) << error;
  EXPECT_EQ(hits[0].p(), expected[0].p());
  EXPECT_EQ(hits[0].q(), expected[0].q());
  EXPECT_EQ(hits[0].container_p(), expected[0].container_p());
  EXPECT_EQ(hits[0].container_q(), expected[0].container_q());
  EXPECT_LT(hits[0].container_p(), hits[0].p());
  EXPECT_EQ(hits[0].score(), expected[0].score());
  EXPECT_TRUE(meadow->rank("absent", "paint", pipeline, &error).empty());
  EXPECT_TRUE(error.empty()) << error;
  EXPECT_EQ(meadow->rank("cobalt", "paint", "stop stem bm25", &error).size(), 2u)
      << error;
  EXPECT_TRUE(meadow->rank("cobalt", "missing", "stop stem bm25", &error).empty());
  EXPECT_FALSE(error.empty());
  error.clear();
  EXPECT_TRUE(meadow->rank("cobalt", "paint", "bad-stage", &error).empty());
  EXPECT_FALSE(error.empty());
  error.clear();

  if (warren->name() == "remote") {
    // random:bm25 chooses parameters at construction. Reusing the ranker
    // keeps them across requests, even with a different intervening query.
    const std::string random = "random:bm25 stem bm25";
    auto first = meadow->rank("cobalt", "paint", random, &error);
    ASSERT_EQ(first.size(), 2u) << error;
    EXPECT_EQ(meadow->rank("chalk", "paint", random, &error).size(), 1u);
    auto again = meadow->rank("cobalt", "paint", random, &error);
    ASSERT_EQ(again.size(), 2u) << error;
    EXPECT_EQ(first.front().score(), again.front().score());
  }
  auto before = meadow->rank("cobalt", "paint", pipeline, &error);
  ASSERT_EQ(before.size(), 1u) << error;
  EXPECT_TRUE(warren->started());
  warren->end();
  ASSERT_TRUE(append_text(warren, "./sample-6.txt", "umber", &error)) << error;
  ASSERT_TRUE(meadow->forage(files, ":", "tf-idf", "paint", &error, 1)) << error;
  warren->start();
  auto after = meadow->rank("cobalt", "paint", pipeline, &error);
  ASSERT_EQ(after.size(), 1u) << error;
  EXPECT_GT(after.front().score(), before.front().score());
  warren->end();
}
} // namespace

TEST(Meadow, LocalOperations) {
  std::string error;
  auto path = std::filesystem::path(testing::TempDir()) / "operations.meadow";
  auto warren = cottontail::meadowlark::create_meadow(path.string(), &error);
  ASSERT_NE(warren, nullptr) << error;
  check_meadow_operations(warren);
}

TEST(Meadow, RemoteOperations) {
  TestServer server;
  ASSERT_TRUE(server.start());
  std::string error;
  auto warren = server.connect(&error);
  ASSERT_NE(warren, nullptr) << error;
  check_meadow_operations(warren);
}

TEST(RemoteWarren, TaggedJSON) {
  TestServer server;
  ASSERT_TRUE(server.start());
  std::string error;
  auto writer = server.connect(&error);
  ASSERT_NE(writer, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::tag(writer, "note", R"({"text":"hello"})",
                                        &error)) << error;
  auto reader = server.connect(&error);
  ASSERT_NE(reader, nullptr) << error;
  reader->start();
  for (const auto &feature : {"#note", "#"}) {
    auto hopper = reader->hopper_from_gcl(feature, &error);
    ASSERT_NE(hopper, nullptr) << error;
    addr p, q;
    hopper->tau(cottontail::minfinity + 1, &p, &q);
    ASSERT_LT(p, maxfinity);
    std::string external;
    ASSERT_TRUE(cottontail::json_convert(reader->txt()->translate(p, q),
                                         &external, &error)) << error;
    json expected = {{"text", "hello"}};
    if (std::string(feature) == "#")
      expected = {{"type", "tag"}, {"tag", "#note"}, {"example", expected}};
    EXPECT_EQ(json::parse(external), expected);
  }
  reader->end();
}

TEST(RemoteWarren, MonitorSyncsText) {
  using namespace std::chrono_literals;
  TestServer server;
  ASSERT_TRUE(server.start(true));
  std::string error;
  auto reader = server.connect(&error);
  ASSERT_NE(reader, nullptr) << error;
  auto directory = std::filesystem::path(server.meadow()).parent_path() / "sub";
  std::filesystem::create_directory(directory);
  auto source = directory / "message.txt";
  const std::string name = "./sub/message.txt";

  auto wait_for = [&](const std::string &path, const std::string &expected) {
    auto deadline = std::chrono::steady_clock::now() + 12s;
    do {
      reader->start();
      auto hopper = reader->hopper_from_gcl(
          expected.empty() ? path : "(<< : " + path + ")",
          &error);
      addr p, q;
      bool found = false;
      if (hopper != nullptr) {
        hopper->tau(cottontail::minfinity + 1, &p, &q);
        if (expected.empty()) {
          found = p == maxfinity;
        } else if (p != maxfinity &&
                   reader->txt()->translate(p, q).starts_with(expected)) {
          hopper->tau(p + 1, &p, &q);
          found = p == maxfinity;
        }
      }
      reader->end();
      if (found)
        return true;
      std::this_thread::sleep_for(100ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };

  std::ofstream(source) << "first version";
  ASSERT_TRUE(wait_for(name, "first version")) << error;
  std::ofstream(source) << "second version";
  ASSERT_TRUE(wait_for(name, "second version")) << error;

  auto temporary = directory / "message.tmp";
  const std::string temp_name = "./sub/message.tmp";
  std::ofstream(temporary) << "editor save";
  // Let the temporary file reach the index so its removal is observable.
  ASSERT_TRUE(wait_for(temp_name, "editor save")) << error;
  std::filesystem::rename(temporary, source);
  ASSERT_TRUE(wait_for(name, "editor save")) << error;
  ASSERT_TRUE(wait_for(temp_name, "")) << error;

  const std::string table = "./sub/collection.tsv";
  std::ofstream(directory / "collection.tsv") << "1\tpurple sparklers\n";
  ASSERT_TRUE(wait_for(table, "1")) << error;
  auto table_interval = [&] {
    reader->start();
    auto rows = reader->hopper_from_gcl("(<< : ./sub/collection.tsv)", &error);
    addr p, q;
    rows->tau(0, &p, &q);
    reader->end();
    return std::pair{p, q};
  };
  auto original = table_interval();
  ASSERT_NE(original.first, maxfinity);
  {
    auto meadow = cottontail::meadowlark::Meadow::make(reader, &error);
    ASSERT_NE(meadow, nullptr) << error;
    ASSERT_TRUE(meadow->forage({table}, ":1:", "tf-idf", "",
                               {{"container", ":"}, {"id", ":0:"}}, &error, 1))
        << error;
  }
  auto edited = directory / "edited.txt";
  std::ofstream(edited) << "before";
  ASSERT_TRUE(wait_for("./sub/edited.txt", "before")) << error;
  auto previous_time = std::filesystem::last_write_time(edited);

  // Change the workspace while the server is stopped. The ignore file must
  // keep the new .tmp out, while the tracked source disappears from the index.
  reader.reset();
  server.stop();
  std::ofstream(edited) << "different size while offline";
  std::filesystem::last_write_time(edited, previous_time);
  ASSERT_TRUE(std::filesystem::remove(source));
  auto git = directory.parent_path() / ".git";
  std::filesystem::create_directory(git);
  std::ofstream(git / "config") << "repository metadata";
  std::ofstream(directory / ".git") << "gitdir: elsewhere\n";
  std::ofstream(directory / ".gitignore") << "*.tmp\n!.git\n";
  std::ofstream(temporary) << "ignored";
  std::ofstream(directory / "offline") << "created offline";
  ASSERT_TRUE(server.start(true));
  reader = server.connect(&error);
  ASSERT_NE(reader, nullptr) << error;
  ASSERT_TRUE(wait_for("./sub/edited.txt", "different size while offline"))
      << error;
  ASSERT_TRUE(wait_for("./sub/offline", "created offline")) << error;
  ASSERT_TRUE(wait_for("./.git/config", "")) << error;
  ASSERT_TRUE(wait_for("./sub/.git", "")) << error;
  ASSERT_TRUE(wait_for(name, "")) << error;
  ASSERT_TRUE(wait_for(temp_name, "")) << error;
  EXPECT_EQ(table_interval(), original);
  reader->start();
  auto stats = cottontail::meadowlark::TfIdfStats::make("", reader, &error);
  EXPECT_NE(stats, nullptr) << error;
  reader->end();
}

TEST(RemoteWarren, SessionsAndDisconnect) {
  TestServer server;
  ASSERT_TRUE(server.start());
  std::string error;
  std::shared_ptr<cottontail::Warren> reader = server.connect(&error);
  ASSERT_NE(reader, nullptr) << error;
  EXPECT_EQ(reader->name(), "remote");
  ASSERT_NE(reader->tokenizer(), nullptr);
  std::string format;
  ASSERT_TRUE(reader->get_parameter("format", &format, &error)) << error;
  EXPECT_EQ(format, "meadowlark");
  EXPECT_FALSE(reader->set_parameter("format", "other", &error));
  auto writer = reader->clone(&error);
  ASSERT_NE(writer, nullptr) << error;
  EXPECT_FALSE(writer->started());
  reader->start();
  addr p, q;
  EXPECT_FALSE(reader->txt()->range(&p, &q));
  EXPECT_EQ(reader->default_container(), ":");
  ASSERT_NE(reader->stemmer(), nullptr);
  EXPECT_EQ(reader->stemmer()->stem("running"), "porter:run");
  ASSERT_TRUE(writer->transaction(&error)) << error;
  ASSERT_TRUE(writer->appender()->append("remote café\n", &p, &q, &error))
      << error;
  ASSERT_NE(writer->featurizer(), nullptr);
  auto featurizer = writer->featurizer();
  EXPECT_EQ(featurizer->name(), "json");
  std::string wrapped_name, wrapped_recipe;
  ASSERT_TRUE(cottontail::unwrap(featurizer->recipe(), &wrapped_name,
                                 &wrapped_recipe, &error))
      << error;
  EXPECT_EQ(wrapped_name, "hashing");
  EXPECT_TRUE(wrapped_recipe.empty());
  const addr short_feature = featurizer->featurize("café");
  EXPECT_EQ(featurizer->translate(short_feature), "café");
  const addr feature = featurizer->featurize("probe:remote");
  ASSERT_GT(feature, cottontail::null_feature);
  constexpr addr payload = cottontail::minfinity + 42;
  ASSERT_TRUE(writer->annotator()->annotate(feature, p, q, payload, &error))
      << error;
  ASSERT_TRUE(writer->ready(&error)) << error;
  writer->commit();

  EXPECT_EQ(reader->txt()->tokens(), 0);
  auto snapshot = reader->clone(&error);
  ASSERT_NE(snapshot, nullptr) << error;
  ASSERT_TRUE(snapshot->started());
  EXPECT_EQ(snapshot->txt()->tokens(), 0);

  reader->end();
  reader->start();
  EXPECT_GT(reader->txt()->tokens(), 0);
  EXPECT_EQ(reader->idx()->count(feature), 1);
  EXPECT_GT(reader->idx()->vocab(), 0);
  EXPECT_EQ(snapshot->txt()->tokens(), 0);
  snapshot->end();
  snapshot.reset();
  auto text = reader->hopper_from_gcl("remote", &error);
  ASSERT_NE(text, nullptr) << error;
  text->tau(0, &p, &q);
  ASSERT_LT(p, maxfinity);
  addr first, last;
  ASSERT_TRUE(reader->txt()->range(&first, &last));
  EXPECT_LE(first, p);
  EXPECT_GE(last, p + 1);
  EXPECT_NE(reader->txt()->translate(p, p + 1).find("remote café"),
            std::string::npos);
  text.reset();

  auto packed = reader->idx()->hopper(feature);
  ASSERT_NE(packed, nullptr);
  reader.reset();
  addr value;
  packed->tau(0, &p, &q, &value);
  ASSERT_LT(p, maxfinity);
  EXPECT_EQ(value, payload);
  using cottontail::Hopper;
  expect_seek(*packed, &Hopper::rho, q, p, q, payload);
  expect_seek(*packed, &Hopper::uat, q, p, q, payload);
  expect_seek(*packed, &Hopper::ohr, p, p, q, payload);
  EXPECT_EQ(packed->L(q), p);
  EXPECT_EQ(packed->R(p), q);
  check_wire_lifecycle(server.socket_path());

  server.stop();
  addr cached_p, cached_q;
  EXPECT_TRUE(writer->consolidated());
  packed->tau(0, &cached_p, &cached_q);
  EXPECT_EQ(cached_p, p);
  EXPECT_EQ(cached_q, q);
  packed->tau(p + 1, &p, &q);
  EXPECT_EQ(p, maxfinity);
  EXPECT_EQ(q, maxfinity);
  EXPECT_FALSE(writer->transaction(&error));
  EXPECT_NE(error.find("connection lost"), std::string::npos) << error;
  EXPECT_EQ(featurizer->featurize("probe:remote"), cottontail::null_feature);
  EXPECT_TRUE(featurizer->translate(short_feature).empty());
}

TEST(RemoteWarren, RecreateWithStaleSocket) {
  TestServer server;
  ASSERT_TRUE(server.start());
  std::string error;
  ASSERT_NE(server.connect(&error), nullptr) << error;
  EXPECT_FALSE(std::filesystem::exists(server.meadow() + "/meadowlark.url"));
  EXPECT_EQ(cottontail::WLock::recreate("bigwig", server.meadow(), &error),
            nullptr);
  EXPECT_TRUE(std::filesystem::is_socket(server.socket_path()));
  server.stop();
  ASSERT_TRUE(std::filesystem::is_socket(server.socket_path()));
  ASSERT_NE(cottontail::WLock::recreate("bigwig", server.meadow(), &error),
            nullptr)
      << error;
  EXPECT_FALSE(std::filesystem::exists(server.socket_path()));
}

TEST(RemoteWarren, EraseAndAbort) {
  TestServer server;
  ASSERT_TRUE(server.start());
  std::string error;
  auto warren = server.connect(&error);
  ASSERT_NE(warren, nullptr) << error;

  addr p, q;
  ASSERT_TRUE(warren->transaction(&error)) << error;
  ASSERT_TRUE(warren->appender()->append("persistent text\n", &p, &q, &error))
      << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->commit();
  warren->start();
  ASSERT_TRUE(warren->txt()->range(&p, &q));
  warren->end();

  ASSERT_TRUE(warren->transaction(&error)) << error;
  ASSERT_TRUE(warren->annotator()->erase(p, q, &error)) << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->abort();
  warren->start();
  EXPECT_NE(warren->txt()->translate(p, q).find("persistent text"),
            std::string::npos);
  warren->end();

  ASSERT_TRUE(warren->transaction(&error)) << error;
  ASSERT_TRUE(warren->annotator()->erase(p, q, &error)) << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->commit();
  warren->start();
  EXPECT_TRUE(warren->txt()->translate(p, q).empty());
  auto deleted = warren->hopper_from_gcl("persistent", &error);
  ASSERT_NE(deleted, nullptr) << error;
  deleted->tau(0, &p, &q);
  EXPECT_EQ(p, maxfinity);
  EXPECT_EQ(q, maxfinity);
  warren->end();
}
