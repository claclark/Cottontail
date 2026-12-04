#ifndef COTTONTAIL_MEADOWLARK_MEADOW_H_
#define COTTONTAIL_MEADOWLARK_MEADOW_H_

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "src/ranking.h"
#include "src/warren.h"

namespace cottontail::meadowlark {

namespace remote_protocol {
class Connection;
}

class Meadow {
public:
  static std::shared_ptr<Meadow> make(std::shared_ptr<Warren> warren,
                                      std::string *error = nullptr);
  std::shared_ptr<Warren> warren() const { return warren_; }
  bool tag(const std::string &tag, const std::string &json,
           std::string *error = nullptr);
  bool forage(const std::vector<std::string> &filenames,
              const std::string &query, const std::string &name,
              const std::string &tag,
              const std::map<std::string, std::string> &parameters,
              std::string *error = nullptr, size_t threads = 0);
  bool forage(const std::vector<std::string> &filenames,
              const std::string &query, const std::string &name,
              const std::string &tag, std::string *error = nullptr,
              size_t threads = 0);
  std::vector<RankingResult>
  rank(const std::string &query, const std::string &tag,
       const std::string &pipeline,
       std::string *error = nullptr);

  std::vector<RankingResult> ssr(const std::string &query,
                                 const std::string &container, size_t depth,
                                 std::string *error = nullptr);
  std::vector<RankingResult> ssr(const std::string &query, size_t depth,
                                 std::string *error = nullptr) {
    return ssr(query, ":", depth, error);
  }

  Meadow(const Meadow &) = delete;
  Meadow &operator=(const Meadow &) = delete;
  Meadow(Meadow &&) = delete;
  Meadow &operator=(Meadow &&) = delete;

private:
  Meadow() = default;
  bool forage_impl(const std::vector<std::string> &filenames,
                   const std::string &query, const std::string &name,
                   const std::string &tag,
                   const std::map<std::string, std::string> *parameters,
                   std::string *error, size_t threads);
  bool remote_tag(const std::string &tag, const std::string &json,
                  std::string *error);
  bool remote_forage(const std::vector<std::string> &filenames,
                     const std::string &query, const std::string &name,
                     const std::string &tag,
                     const std::map<std::string, std::string> *parameters,
                     std::string *error, size_t threads);
  std::shared_ptr<Warren> warren_;
  std::shared_ptr<remote_protocol::Connection> connection_;
};

} // namespace cottontail::meadowlark

#endif // COTTONTAIL_MEADOWLARK_MEADOW_H_
