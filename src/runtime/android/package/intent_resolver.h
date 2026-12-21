// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace venture::private_app {
// Framework IntentFilter.match has already checked action, MIME type, URI and
// categories. A stronger data match orders results but cannot settle a chooser tie.
struct IntentMatch {
  int priority, preferred_order;
  bool is_default;
  int match;

  auto preference() const { return std::tie(priority, preferred_order, is_default); }
  bool precedes(const IntentMatch& other) const {
    if (preference() != other.preference()) return preference() > other.preference();
    return match > other.match;
  }
};

struct IntentCandidate {
  IntentMatch score;
  int component;
  int index;
};

inline std::vector<int> rank_candidates(std::vector<IntentCandidate> candidates) {
  std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
    return a.score.precedes(b.score);
  });
  std::unordered_set<int> seen;
  std::vector<int> order;
  for (const auto& candidate : candidates)
    if (seen.insert(candidate.component).second) order.push_back(candidate.index);
  return order;
}
}
