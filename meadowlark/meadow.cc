#include "meadowlark/meadow.h"

#include <utility>

#include "meadowlark/meadowlark.h"
#include "meadowlark/remote_protocol.h"
#include "meadowlark/remote_warren.h"
#include "meadowlark/ranking_cache.h"

namespace cottontail::meadowlark {

std::shared_ptr<Meadow> Meadow::make(std::shared_ptr<Warren> warren,
                                     std::string *error) {
  if (warren == nullptr) {
    safe_error(error) = "Missing Warren";
    return nullptr;
  }
  if (!is_meadow(warren, error))
    return nullptr;
  auto meadow = std::shared_ptr<Meadow>(new Meadow());
  meadow->warren_ = warren;
  if (auto remote = std::dynamic_pointer_cast<RemoteWarren>(warren))
    meadow->connection_ = remote->connection_;
  return meadow;
}

bool Meadow::tag(const std::string &name, const std::string &json,
                 std::string *error) {
  if (connection_)
    return remote_tag(name, json, error);
  return meadowlark::tag(warren_, name, json, error);
}

bool Meadow::forage(const std::vector<std::string> &filenames,
                    const std::string &query, const std::string &name,
                    const std::string &tag,
                    const std::map<std::string, std::string> &parameters,
                    std::string *error, size_t threads) {
  return forage_impl(filenames, query, name, tag, &parameters, error, threads);
}

bool Meadow::forage(const std::vector<std::string> &filenames,
                    const std::string &query, const std::string &name,
                    const std::string &tag, std::string *error,
                    size_t threads) {
  return forage_impl(filenames, query, name, tag, nullptr, error, threads);
}

bool Meadow::forage_impl(const std::vector<std::string> &filenames,
                         const std::string &query, const std::string &name,
                         const std::string &tag,
                         const std::map<std::string, std::string> *parameters,
                         std::string *error, size_t threads) {
  if (connection_)
    return remote_forage(filenames, query, name, tag, parameters, error,
                         threads);
  if (warren_->transacting()) {
    safe_error(error) = "Cannot forage inside a write transaction";
    return false;
  }
  auto worker = warren_;
  if (worker->started()) {
    // forage_all needs a fresh inventory. Preserve the caller's snapshot.
    worker = warren_->clone(error);
    if (!worker)
      return false;
    worker->end();
  }
  if (parameters)
    return forage_all(worker, filenames, query, name, tag, *parameters, error,
                      threads);
  return forage_all(worker, filenames, query, name, tag, error, threads);
}

namespace {
std::vector<RankingResult> decode_ranking(const json &hits, std::string *error) {
  if (hits.is_null())
    return {};
  if (!hits.is_array()) {
    safe_error(error) = "Expected a Meadowlark ranking";
    return {};
  }
  std::vector<RankingResult> ranking;
  ranking.reserve(hits.size());
  for (const auto &hit : hits) {
    using remote_protocol::addr_field;
    addr p, q, container_p, container_q, score;
    if (!addr_field(hit, "p", &p) || !addr_field(hit, "q", &q) ||
        !addr_field(hit, "container_p", &container_p) ||
        !addr_field(hit, "container_q", &container_q) ||
        !addr_field(hit, "score", &score)) {
      safe_error(error) = "Invalid Meadowlark ranking result";
      return {};
    }
    ranking.emplace_back(p, q, container_p, container_q, addr2fval(score));
  }
  return ranking;
}
} // namespace

std::vector<RankingResult>
Meadow::rank(const std::string &query, const std::string &tag,
             const std::string &pipeline, std::string *error) {
  if (connection_) {
    json hits = connection_->request(
        "meadow", "rank",
        {{"query", query}, {"tag", tag}, {"pipeline", pipeline}}, error);
    return decode_ranking(hits, error);
  }
  RankingCache ranking;
  return ranking.rank(warren_, query, tag, pipeline, error);
}

std::vector<RankingResult>
Meadow::ssr(const std::string &query, const std::string &container,
            size_t depth, std::string *error) {
  if (connection_) {
    json hits = connection_->request(
        "meadow", "ssr",
        {{"query", query}, {"container", container}, {"depth", depth}}, error);
    return decode_ranking(hits, error);
  }
  bool started = warren_->started();
  if (!started)
    warren_->start();
  auto hits = ssr_ranking(warren_, query, container, depth);
  if (!started)
    warren_->end();
  return hits;
}

bool Meadow::remote_tag(const std::string &tag, const std::string &value,
                        std::string *error) {
  return connection_->acknowledge("meadow", "tag",
                                  {{"tag", tag}, {"json", value}}, error);
}

bool Meadow::remote_forage(const std::vector<std::string> &filenames,
                           const std::string &query, const std::string &name,
                           const std::string &tag,
                           const std::map<std::string, std::string> *parameters,
                           std::string *error, size_t threads) {
  json arguments = {{"filenames", filenames},
                    {"query", query},
                    {"name", name},
                    {"tag", tag},
                    {"threads", threads}};
  if (parameters)
    arguments["parameters"] = *parameters;
  return connection_->acknowledge("meadow", "forage", std::move(arguments),
                                  error);
}

} // namespace cottontail::meadowlark
