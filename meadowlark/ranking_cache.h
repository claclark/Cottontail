#ifndef COTTONTAIL_MEADOWLARK_RANKING_CACHE_H_
#define COTTONTAIL_MEADOWLARK_RANKING_CACHE_H_

#include "src/ranker.h"

namespace cottontail::meadowlark {

// A session owns one cache and clears it when its Warren ends the snapshot.
class RankingCache {
public:
  std::vector<RankingResult> rank(std::shared_ptr<Warren> warren,
                                  const std::string &query, const std::string &tag,
                                  const std::string &pipeline, std::string *error);
  void clear() { ranker_.reset(); }

private:
  std::shared_ptr<Ranker> ranker_;
  std::string tag_;
  std::string pipeline_;
};

} // namespace cottontail::meadowlark

#endif // COTTONTAIL_MEADOWLARK_RANKING_CACHE_H_
