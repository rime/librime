//
// Copyright RIME Developers
// Distributed under the BSD License
//
// simplistic sentence-making
//
// 2011-10-06 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <functional>

#include <utf8.h>

#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/dict/vocabulary.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>

namespace rime {

// internal data structure used during the sentence making process.
// the output line of the algorithm is transformed to an<Sentence>.
struct Line {
  // be sure the pointer to predecessor Line object is stable. it works since
  // pointer to values stored in std::map and std::unordered_map are stable.
  const Line* predecessor;
  // as long as the word graph lives, pointers to entries are valid.
  const DictEntry* entry;
  size_t end_pos;
  double weight;
  size_t text_hash;  // for dedup

  static const Line kEmpty;

  bool empty() const { return !predecessor && !entry; }

  string last_word() const { return entry ? entry->text : string(); }

  struct Components {
    vector<const Line*> lines;

    Components(const Line* line) {
      for (const Line* cursor = line; !cursor->empty();
           cursor = cursor->predecessor) {
        lines.push_back(cursor);
      }
    }

    decltype(lines.crbegin()) begin() const { return lines.crbegin(); }
    decltype(lines.crend()) end() const { return lines.crend(); }
  };

  Components components() const { return Components(this); }

  string text() const {
    string result;
    for (const auto* c : components())
      result += c->entry->text;
    return result;
  }

  string context() const {
    // look back 2 words
    return empty() ? string()
           : !predecessor || predecessor->empty()
               ? last_word()
               : predecessor->last_word() + last_word();
  }

  vector<size_t> word_lengths() const {
    vector<size_t> lengths;
    size_t last_end_pos = 0;
    for (const auto* c : components()) {
      lengths.push_back(c->end_pos - last_end_pos);
      last_end_pos = c->end_pos;
    }
    return lengths;
  }
};

const Line Line::kEmpty{nullptr, nullptr, 0, 0.0, 0};

inline static Grammar* create_grammar(Config* config) {
  if (auto* grammar = Grammar::Require("grammar")) {
    return grammar->Create(config);
  }
  return nullptr;
}

Poet::Poet(const Language* language, Config* config, Compare compare)
    : language_(language), grammar_(create_grammar(config)), compare_(compare) {
  if (config)
    config->GetInt("grammar/collocation_max_length", &collocation_span_);
}

Poet::~Poet() = default;

bool Poet::CompareWeight(const Line& one, const Line& other) {
  return one.weight < other.weight;
}

// returns true if one is less than other.
bool Poet::LeftAssociateCompare(const Line& one, const Line& other) {
  if (one.weight < other.weight)
    return true;
  if (one.weight == other.weight) {
    auto one_word_lens = one.word_lengths();
    auto other_word_lens = other.word_lengths();
    // less words is more favorable
    if (one_word_lens.size() > other_word_lens.size())
      return true;
    if (one_word_lens.size() == other_word_lens.size()) {
      return std::lexicographical_compare(
          one_word_lens.begin(), one_word_lens.end(), other_word_lens.begin(),
          other_word_lens.end());
    }
  }
  return false;
}

// keep the best line candidate per last phrase
using LineCandidates = hash_map<string, Line>;

template <int N>
static vector<const Line*> find_top_candidates(const LineCandidates& candidates,
                                               Poet::Compare compare) {
  vector<const Line*> top;
  top.reserve(N + 1);
  for (const auto& candidate : candidates) {
    auto pos = std::upper_bound(
        top.begin(), top.end(), &candidate.second,
        [&](const Line* a, const Line* b) { return compare(*b, *a); });  // desc
    if (pos - top.begin() >= N)
      continue;
    top.insert(pos, &candidate.second);
    if (top.size() > N)
      top.pop_back();
  }
  return top;
}

using UpdateLineCandidate = function<void(const Line& candidate)>;

struct BeamSearch {
  using State = LineCandidates;

  static constexpr int kMaxLineCandidates = 7;

  static void Initiate(State& initial_state) {
    initial_state.emplace("", Line::kEmpty);
  }

  static void ForEachCandidate(const State& state,
                               Poet::Compare compare,
                               UpdateLineCandidate update) {
    auto top_candidates =
        find_top_candidates<kMaxLineCandidates>(state, compare);
    for (const auto* candidate : top_candidates) {
      update(*candidate);
    }
  }

  static Line& BestLineToUpdate(State& state, const Line& new_line) {
    return state[new_line.entry->text];
  }

  static const Line& BestLineInState(const State& final_state,
                                     const Poet::Compare& compare) {
    const Line* best = nullptr;
    for (const auto& candidate : final_state) {
      if (!best || compare(*best, candidate.second)) {
        best = &candidate.second;
      }
    }
    return best ? *best : Line::kEmpty;
  }
};

struct DynamicProgramming {
  using State = Line;

  static void Initiate(State& initial_state) { initial_state = Line::kEmpty; }

  static void ForEachCandidate(const State& state,
                               Poet::Compare /*compare*/,
                               UpdateLineCandidate update) {
    update(state);
  }

  static Line& BestLineToUpdate(State& state, const Line& /*new_line*/) {
    return state;
  }

  static Line BestLineInState(const State& final_state,
                              const Poet::Compare& /*compare*/) {
    return final_state;
  }
};

template <class Strategy>
an<Sentence> Poet::MakeSentenceWithStrategy(const WordGraph& graph,
                                            size_t total_length,
                                            const string& preceding_text) {
  map<int, typename Strategy::State> states;
  Strategy::Initiate(states[0]);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (states.find(start_pos) == states.end())
      continue;
    DLOG(INFO) << "start pos: " << start_pos;
    const auto& source_state = states[start_pos];
    const auto update = [this, &states, &sv, start_pos, total_length,
                         &preceding_text](const Line& candidate) {
      const string& context =
          candidate.empty() ? preceding_text : candidate.context();
      for (const auto& ev : sv.second) {
        size_t end_pos = ev.first;
        if (start_pos == 0 && end_pos == total_length)
          continue;  // exclude single word from the result
        DLOG(INFO) << "end pos: " << end_pos;
        bool is_rear = end_pos == total_length;
        auto& target_state = states[end_pos];
        // extend candidates with dict entries on a valid edge.
        const DictEntryList& entries = ev.second;
        for (const auto& entry : entries) {
          double weight = candidate.weight +
                          Grammar::Evaluate(context, entry->text, entry->weight,
                                            is_rear, grammar_.get());
          Line new_line{&candidate, entry.get(), end_pos, weight, 0};
          Line& best = Strategy::BestLineToUpdate(target_state, new_line);
          if (best.empty() || compare_(best, new_line)) {
            DLOG(INFO) << "updated line ending at " << end_pos
                       << " with text: ..." << new_line.last_word()
                       << " weight: " << new_line.weight;
            best = new_line;
          }
        }
      }
    };
    Strategy::ForEachCandidate(source_state, compare_, update);
  }
  auto found = states.find(total_length);
  if (found == states.end() || found->second.empty())
    return nullptr;
  const Line& best = Strategy::BestLineInState(found->second, compare_);
  auto sentence = New<Sentence>(language_);
  for (const auto* c : best.components()) {
    if (!c->entry)
      continue;
    sentence->Extend(*c->entry, c->end_pos, c->weight);
  }
  return sentence;
}

an<Sentence> Poet::MakeSentence(const WordGraph& graph,
                                size_t total_length,
                                const string& preceding_text) {
  return grammar_ ? MakeSentenceWithStrategy<BeamSearch>(graph, total_length,
                                                         preceding_text)
                  : MakeSentenceWithStrategy<DynamicProgramming>(
                        graph, total_length, preceding_text);
}

namespace {

// A long sentence need not exist verbatim in the model. A complete model
// window must cover the entire changed span and its neighboring context.
// Short sentences are handled exclusively by the full-key matches.
bool HasChangedWindow(const string& primary,
                      const string& text,
                      GrammarWithMatch& model,
                      size_t span) {
  vector<size_t> offsets{0};
  for (auto it = text.begin(); it != text.end();) {
    utf8::next(it, text.end());
    offsets.push_back(it - text.begin());
  }
  const size_t length = offsets.size() - 1;
  if (span < 2 || length <= span)
    return false;

  size_t begin = 0;
  while (begin < length &&
         primary.compare(offsets[begin], offsets[begin + 1] - offsets[begin],
                         text, offsets[begin],
                         offsets[begin + 1] - offsets[begin]) == 0)
    ++begin;
  size_t end = length;
  size_t primary_end = primary.size();
  while (end > begin) {
    const size_t bytes = offsets[end] - offsets[end - 1];
    if (primary_end < offsets[begin] + bytes ||
        primary.compare(primary_end - bytes, bytes, text, offsets[end - 1],
                        bytes) != 0)
      break;
    --end;
    primary_end -= bytes;
  }
  if (begin == end || end - begin >= span)
    return false;

  // Include unchanged context on both sides whenever present, rather than
  // accepting a model key for just the substituted word.
  const size_t required_end = end + (end < length ? 1 : 0);
  const size_t first = required_end > span ? required_end - span : 0;
  const size_t last = std::min(length - span, begin ? begin - 1 : 0);
  for (size_t start = first; start <= last; ++start) {
    const size_t left = offsets[start];
    const size_t middle = offsets[start + span / 2];
    const size_t right = offsets[start + span];
    const string prefix = text.substr(left, middle - left);
    bool matched = false;
    model.QueryWithMatch(prefix, text.substr(middle, right - middle), false,
                         prefix, matched);
    if (matched)
      return true;
  }
  return false;
}

}  // namespace

// Make `max_sentences` sentences using beam search and dp on word graph.
//
// There is no strategy because it unconditionally use grammar.
deque<an<Sentence>> Poet::MakeSentences(const WordGraph& graph,
                                        size_t total_length,
                                        const string& preceding_text,
                                        size_t max_sentences,
                                        double cutoff_threshold) {
  return MakeSentences(graph, total_length, preceding_text, max_sentences,
                       cutoff_threshold, false);
}

bool Poet::HasExactModel() const {
  const auto* model = dynamic_cast<const GrammarWithMatch*>(grammar_.get());
  return model && model->HasModel();
}

deque<an<Sentence>> Poet::MakeSentences(
    const WordGraph& graph,
    size_t total_length,
    const string& preceding_text,
    size_t max_sentences,
    double cutoff_threshold,
    bool exact_match,
    bool keep_first,
    const hash_set<string>& excluded,
    const function<bool(const Sentence&)>& accept) {
  if (!max_sentences)
    return {};
  auto* model =
      exact_match ? dynamic_cast<GrammarWithMatch*>(grammar_.get()) : nullptr;
  if (model && !model->HasModel())
    model = nullptr;
  if (exact_match && !model && !keep_first)
    return {};
  size_t beam_width =
      max_sentences * 3;  // allow more possibilities during search
  using State = std::list<Line>;
  map<int, State> states;
  states[0].push_back(Line::kEmpty);
  State supported;
  // Give nearby cut prefixes one more word from the graph. Their
  // model-scored continuations supply alternatives to the ordinary result.
  struct Alternatives {
    State pending;
    State scored;
  };
  enum class Path { kOrdinary, kPending, kScored };
  map<int, Alternatives> alternatives;
  const Alternatives empty;
  const auto can_retain = [](const State& state, double weight, size_t limit) {
    return state.size() < limit || weight > state.back().weight;
  };
  const auto retain = [&](State& state, const Line& line, size_t limit) {
    if (!can_retain(state, line.weight, limit))
      return line;
    Line discarded = Line::kEmpty;
    auto dup = std::find_if(state.begin(), state.end(), [&](const Line& other) {
      return other.text_hash == line.text_hash &&
             (!model || other.text() == line.text());
    });
    if (dup != state.end()) {
      if (line.weight <= dup->weight)
        return line;
      discarded = *dup;
      state.erase(dup);
    }
    auto it = std::find_if(state.begin(), state.end(), [&](const Line& other) {
      return other.weight < line.weight;
    });
    state.insert(it, line);
    if (state.size() > limit) {
      discarded = state.back();
      state.pop_back();
    }
    return discarded;
  };
  for (const auto& sv : graph) {
    const size_t start_pos = sv.first;
    auto source = states.find(start_pos);
    if (source == states.end())
      continue;
    auto alternate = alternatives.find(start_pos);
    const auto& extra =
        alternate == alternatives.end() ? empty : alternate->second;
    for (const auto& ev : sv.second) {
      const size_t end_pos = ev.first;
      if (end_pos <= start_pos || (start_pos == 0 && end_pos == total_length))
        continue;
      const DictEntryList& entries = ev.second;
      const bool is_rear = end_pos == total_length;
      const bool check_match = model && is_rear;
      auto& target_state = states[end_pos];

      const auto extend = [&](const Line& source_line, Path path) {
        const bool ordinary = path == Path::kOrdinary;
        const bool defer = ordinary && model && max_sentences > 1 && !is_rear;
        const bool try_next_word = path == Path::kPending;
        const string& context =
            source_line.empty() ? preceding_text : source_line.context();
        const string prefix = check_match ? source_line.text() : string();
        for (const auto& entry : entries) {
          bool matched = false;
          const double step =
              check_match || try_next_word
                  ? entry->weight + model->QueryWithMatch(
                                        context, entry->text, is_rear,
                                        check_match ? prefix : context, matched)
                  : Grammar::Evaluate(context, entry->text, entry->weight,
                                      is_rear, grammar_.get());
          if (try_next_word && !matched) {
            // Whole-word supplements always require the complete candidate
            // key. For other paths, the next edge can have local support.
            if (check_match && !keep_first)
              continue;
            bool local = false;
            if (check_match && context != prefix)
              model->QueryWithMatch(context, entry->text, is_rear, context,
                                    local);
            const auto& last_word = source_line.entry->text;
            if (!local && last_word != context && last_word != prefix)
              model->QueryWithMatch(context, entry->text, is_rear, last_word,
                                    local);
            if (!local)
              continue;
          }
          const double weight = source_line.weight + step;
          const bool retain_ordinary =
              ordinary && (!check_match || keep_first) &&
              can_retain(target_state, weight, beam_width);
          const bool retain_alternative =
              !ordinary && (!check_match || keep_first) &&
              can_retain(alternatives[end_pos].scored, weight, max_sentences);
          const bool exact = check_match && matched &&
                             !excluded.contains(prefix + entry->text) &&
                             can_retain(supported, weight, beam_width);
          if (!retain_ordinary && !exact && !defer && !retain_alternative)
            continue;
          size_t new_hash = source_line.text_hash;
          for (char ch : entry->text)
            new_hash = new_hash * 31 + ch;
          const Line new_line{&source_line, entry.get(), end_pos, weight,
                              new_hash};
          if (ordinary) {
            const Line discarded =
                retain_ordinary ? retain(target_state, new_line, beam_width)
                                : new_line;
            if (defer && !discarded.empty())
              retain(alternatives[end_pos].pending, discarded, max_sentences);
          } else if (retain_alternative) {
            retain(alternatives[end_pos].scored, new_line, max_sentences);
          }
          if (exact)
            retain(supported, new_line, beam_width);
        }
      };
      for (const auto& line : source->second)
        extend(line, Path::kOrdinary);
      for (const auto& line : extra.pending)
        extend(line, Path::kPending);
      for (const auto& line : extra.scored)
        extend(line, Path::kScored);
    }
  }

  auto found = states.find(total_length);
  deque<an<Sentence>> results;
  auto make_sentence = [this](const Line& line) {
    auto sentence = New<Sentence>(language_);
    for (const auto* c : line.components()) {
      if (c->entry)
        sentence->Extend(*c->entry, c->end_pos, c->weight);
    }
    return sentence;
  };
  if (model) {
    const size_t limit = keep_first ? max_sentences : max_sentences - 1;
    if (keep_first && found != states.end() && !found->second.empty()) {
      const auto& first = found->second.front();
      results.push_back(make_sentence(first));
      const string primary = first.text();
      const size_t span = std::max(2, collocation_span_);
      const auto retain_local_matches = [&](const State& lines) {
        for (const auto& line : lines) {
          if (!can_retain(supported, line.weight, beam_width))
            break;
          const string text = line.text();
          if (text != primary && !excluded.contains(text) &&
              HasChangedWindow(primary, text, *model, span))
            retain(supported, line, beam_width);
        }
      };
      retain_local_matches(found->second);
      if (auto alternate = alternatives.find(total_length);
          alternate != alternatives.end())
        retain_local_matches(alternate->second.scored);
    }
    for (const auto& line : supported) {
      if (results.size() >= limit)
        break;
      auto sentence = make_sentence(line);
      if (keep_first && !results.empty() &&
          results.front()->text() == sentence->text())
        continue;
      if (!accept || accept(*sentence))
        results.push_back(std::move(sentence));
    }
    return results;
  }
  if (found == states.end() || found->second.empty())
    return {};
  double last_weight;
  double acceleration = 1.0 - 1.0 / (double)max_sentences;
  auto iter = found->second.begin();
  for (size_t i = 0; iter != found->second.end() && i < max_sentences;
       ++i, ++iter) {
    const auto& candidate = *iter;
    double cur_weight = candidate.weight;
    if (i > 0) {
      // idea: if the current sentence is, on average, not too rare when
      // compared to last sentence, we should consider it too
      if (fabs(cur_weight - last_weight) / fabs(last_weight) >
          cutoff_threshold) {
        break;
      }
      // but don't deviate too far from the first weight by accelerating
      // the cutoff threshold. cutoff_threshold becomes
      // ~0.36*cutoff_threshold after N candidates are added.
      cutoff_threshold *= acceleration;
    }
    last_weight = cur_weight;
    results.push_back(make_sentence(candidate));
  }
  return results;
}

}  // namespace rime
