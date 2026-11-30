#ifndef COTTONTAIL_MONITOR_MONITOR_H_
#define COTTONTAIL_MONITOR_MONITOR_H_

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace cottontail {

class Monitor final {
public:
  static std::shared_ptr<Monitor>
  make(const std::string &directory, const std::vector<std::string> &tracked,
       const std::vector<std::string> &patterns,
       const std::vector<std::string> &ignore_files,
       std::filesystem::file_time_type cutoff, std::string *error = nullptr);

  // Single consumer. Both return ./paths relative to the watched directory.
  std::string first(); // Peek, or return "" if the FIFO is empty.
  std::string pop();   // Wait and remove, or return "" after stop and drain.
  void stop();
  ~Monitor();
  Monitor(const Monitor &) = delete;
  Monitor &operator=(const Monitor &) = delete;

private:
  Monitor();
  class Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace cottontail
#endif // COTTONTAIL_MONITOR_MONITOR_H_
