#include "meadowlark/ranking_cache.h"

namespace cottontail::meadowlark {

std::vector<RankingResult>
RankingCache::rank(std::shared_ptr<Warren> warren, const std::string &query,
                   const std::string &tag, const std::string &pipeline,
                   std::string *error) {
  bool started = warren->started();
  if (!started)
    warren->start();
  if (!ranker_ || tag_ != tag || pipeline_ != pipeline) {
    clear();
    auto stats = Stats::make("tf-idf", tag, warren, error);
    if (stats)
      ranker_ = Ranker::from_pipeline(pipeline, stats, error);
    if (ranker_) {
      tag_ = tag;
      pipeline_ = pipeline;
    }
  }
  std::vector<RankingResult> hits;
  if (ranker_)
    hits = (*ranker_)(query);
  if (!started) {
    clear();
    warren->end();
  }
  return hits;
}

} // namespace cottontail::meadowlark
