//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-7-12 Zou xu <zouivex@gmail.com>
//

#ifndef RIME_SYLLABIFIER_H_
#define RIME_SYLLABIFIER_H_

#include <stdint.h>

#include <boost/container/flat_map.hpp>
#include <boost/container/small_vector.hpp>

#include <rime/common.h>
#include <rime_api.h>
#include "spelling.h"

namespace rime {

class Corrector;
class Prism;
class Projection;

using SyllableId = int32_t;

using boost::container::flat_map;
using boost::container::small_flat_map;
using boost::container::small_vector;

struct EdgeProperties : SpellingProperties {
  EdgeProperties(SpellingProperties sup) : SpellingProperties(sup) {};
  EdgeProperties() = default;
  // 切分歧義編碼段的起始位置
  set<size_t> ambiguous_source_positions;
};

// The syllable graph is small and short-lived; flat (vector-backed) maps keep
// its nodes contiguous and avoid one allocation per entry. The innermost maps
// usually hold a single element, so they carry it inline.
// Keep the large syllable-id map tree-backed: schema like T9 pinyin edges can
// contain thousands of syllables, where sorted-vector insertion becomes
// quadratic.
using SpellingMap = map<SyllableId, EdgeProperties>;
using VertexMap = flat_map<size_t, SpellingType>;
using EndVertexMap = flat_map<size_t, SpellingMap>;
using EdgeMap = flat_map<size_t, EndVertexMap>;

// Pointers into the edge properties stored above, filled by Transpose() once
// the edges are complete. Later edge mutation, or a copy of the graph, leaves
// them pointing elsewhere.
using SpellingPropertiesList = small_vector<const EdgeProperties*, 2>;
using SpellingIndex = flat_map<SyllableId, SpellingPropertiesList>;
using SpellingIndices = flat_map<size_t, SpellingIndex>;

struct SyllableGraph {
  size_t input_length = 0;
  size_t interpreted_length = 0;
  VertexMap vertices;
  EdgeMap edges;
  SpellingIndices indices;
};

class Syllabifier {
 public:
  Syllabifier() = default;
  explicit Syllabifier(const string& delimiters,
                       bool enable_completion = false,
                       bool strict_spelling = false,
                       Projection* canonicalizer = nullptr)
      : delimiters_(delimiters),
        enable_completion_(enable_completion),
        strict_spelling_(strict_spelling),
        canonicalizer_(canonicalizer) {}

  RIME_DLL int BuildSyllableGraph(const string& input,
                                  Prism& prism,
                                  SyllableGraph* graph);
  RIME_DLL void EnableCorrection(Corrector* corrector);

 protected:
  void CheckOverlappedSpellings(SyllableGraph* graph, size_t start, size_t end);
  void Transpose(SyllableGraph* graph);

  string delimiters_;
  bool enable_completion_ = false;
  bool strict_spelling_ = false;
  Projection* canonicalizer_ = nullptr;
  Corrector* corrector_ = nullptr;
};

}  // namespace rime

#endif  // RIME_SYLLABIFIER_H_
