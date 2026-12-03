#ifndef COTTONTAIL_MEADOWLARK_REMOTE_PROTOCOL_H_
#define COTTONTAIL_MEADOWLARK_REMOTE_PROTOCOL_H_

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include <sys/un.h>

#include "src/core.h"
#include "src/nlohmann.h"

namespace cottontail::meadowlark::remote_protocol {

constexpr char protocol[] = "meadowlark";
constexpr int version = 0;
constexpr int handshake_timeout = 5;

bool local_address(const std::string &path, sockaddr_un *address,
                   std::string *error = nullptr);

class Socket {
public:
  explicit Socket(int fd) : fd_(fd) {}
  ~Socket();
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;

  int fd() const { return fd_; }
  void close();
  bool configure();
  bool timeout(int seconds);
  bool write_bytes(std::string_view bytes);
  bool write(const json &message);
  bool read(json *message);

private:
  int fd_;
  std::string pending_;
  size_t offset_ = 0;
};

class Connection {
public:
  Connection(std::unique_ptr<Socket> socket, std::string session)
      : socket_(std::move(socket)), session_(std::move(session)) {}
  const std::string &session() const { return session_; }
  bool check(std::string *error);
  json request(const char *component, const char *method, json arguments,
               std::string *error = nullptr, const char *field = "response");
  bool acknowledge(const char *component, const char *method, json arguments,
                   std::string *error = nullptr);
  void complete(const std::string &handle);

private:
  bool available(std::string *error);
  void lost(std::string *error);
  std::mutex mutex_;
  std::unique_ptr<Socket> socket_;
  const std::string session_;
};

const std::string *string_field(const json &object, const char *name);
bool decode_addr(const json &value, addr *address);
bool addr_field(const json &object, const char *name, addr *address);
json interval(addr p, addr q, addr v = 0);
bool greeting(const json &message);

} // namespace cottontail::meadowlark::remote_protocol

#endif // COTTONTAIL_MEADOWLARK_REMOTE_PROTOCOL_H_
