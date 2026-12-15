//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-02 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <queue>
#include <utility>

#include <rime/algo/syllabifier.h>
#include <rime/common.h>
#include <rime/dict/table.h>

namespace rime {

const char kTableFormatLatest[] = "Rime::Table/4.0";
const int kTableFormatLowestCompatible = 4.0;

const char kTableFormatPrefix[] = "Rime::Table/";
const size_t kTableFormatPrefixLen = sizeof(kTableFormatPrefix) - 1;

TableAccessor::TableAccessor(const Code& index_code,
                             const List<table::Entry>* list,
                             double credibility,
                             double quality_len)
    : index_code_(index_code),
      entries_(list->at.get()),
      size_(list->size),
      credibility_(credibility),
      quality_len_(quality_len) {}

TableAccessor::TableAccessor(const Code& index_code,
                             const Array<table::Entry>* array,
                             double credibility,
                             double quality_len)
    : index_code_(index_code),
      entries_(array->at),
      size_(array->size),
      credibility_(credibility),
      quality_len_(quality_len) {}

TableAccessor::TableAccessor(const Code& index_code,
                             const table::TailIndex* code_map,
                             double credibility,
                             double quality_len)
    : index_code_(index_code),
      long_entries_(code_map->at),
      size_(code_map->size),
      credibility_(credibility),
      quality_len_(quality_len) {}

bool TableAccessor::exhausted() const {
  if (entries_ || long_entries_) {
    return !(size_ - cursor_);
  }
  return true;
}

size_t TableAccessor::remaining() const {
  if (entries_ || long_entries_) {
    return size_ - cursor_;
  }
  return 0;
}

const table::Entry* TableAccessor::entry() const {
  if (exhausted())
    return nullptr;
  if (entries_)
    return &entries_[cursor_];
  else
    return &long_entries_[cursor_].entry;
}

const table::Code* TableAccessor::extra_code() const {
  if (!long_entries_ || cursor_ >= size_)
    return nullptr;
  return &long_entries_[cursor_].extra_code;
}

Code TableAccessor::code() const {
  const auto* extra = extra_code();
  if (!extra) {
    return index_code();
  }
  Code code(index_code());
  for (int p : *extra) {
    code.push_back(p);
  }
  return code;
}

bool TableAccessor::Next() {
  if (exhausted())
    return false;
  ++cursor_;
  return !exhausted();
}

bool TableQuery::Advance(SyllableId syllable_id,
                         double credibility,
                         double quality_len,
                         size_t last_pos) {
  if (!Walk(syllable_id)) {
    return false;
  }
  ++level_;
  index_code_.push_back(syllable_id);
  credibility_.push_back(credibility_sum() + credibility);
  quality_len_.push_back(quality_len_sum() + quality_len);
  last_pos_.push_back(last_pos);
  return true;
}

bool TableQuery::Backdate() {
  if (level_ == 0)
    return false;
  --level_;
  if (index_code_.size() > level_) {
    index_code_.pop_back();
    credibility_.pop_back();
    quality_len_.pop_back();
    last_pos_.pop_back();
  }
  return true;
}

void TableQuery::Reset() {
  level_ = 0;
  index_code_.clear();
  credibility_.clear();
  quality_len_.clear();
  last_pos_.clear();
}

inline static bool node_less(const table::TrunkIndexNode& a,
                             const table::TrunkIndexNode& b) {
  return a.key < b.key;
}

static table::TrunkIndexNode* find_node(table::TrunkIndexNode* first,
                                        table::TrunkIndexNode* last,
                                        const SyllableId& key) {
  table::TrunkIndexNode target;
  target.key = key;
  auto* it = std::lower_bound(first, last, target, node_less);
  return it == last || key < it->key ? last : it;
}

bool TableQuery::Walk(SyllableId syllable_id) {
  if (level_ == 0) {
    if (!lv1_index_ || syllable_id < 0 ||
        syllable_id >= static_cast<SyllableId>(lv1_index_->size))
      return false;
    auto* node = &lv1_index_->at[syllable_id];
    if (!node->next_level)
      return false;
    lv2_index_ = &node->next_level->trunk();
  } else if (level_ == 1) {
    if (!lv2_index_)
      return false;
    auto* node = find_node(lv2_index_->begin(), lv2_index_->end(), syllable_id);
    if (node == lv2_index_->end())
      return false;
    if (!node->next_level)
      return false;
    lv3_index_ = &node->next_level->trunk();
  } else if (level_ == 2) {
    if (!lv3_index_)
      return false;
    auto* node = find_node(lv3_index_->begin(), lv3_index_->end(), syllable_id);
    if (node == lv3_index_->end())
      return false;
    if (!node->next_level)
      return false;
    lv4_index_ = &node->next_level->tail();
  } else {
    return false;
  }
  return true;
}

inline static Code add_syllable(Code code, SyllableId syllable_id) {
  code.push_back(syllable_id);
  return code;
}

TableAccessor TableQuery::Access(SyllableId syllable_id,
                                 double credibility,
                                 double quality_len) const {
  credibility += credibility_sum();
  quality_len += quality_len_sum();
  if (level_ == 0) {
    if (!lv1_index_ || syllable_id < 0 ||
        syllable_id >= static_cast<SyllableId>(lv1_index_->size))
      return TableAccessor();
    auto* node = &lv1_index_->at[syllable_id];
    return TableAccessor(add_syllable(index_code_, syllable_id), &node->entries,
                         credibility, quality_len);
  } else if (level_ == 1 || level_ == 2) {
    auto* index = (level_ == 1) ? lv2_index_ : lv3_index_;
    if (!index)
      return TableAccessor();
    auto* node = find_node(index->begin(), index->end(), syllable_id);
    if (node == index->end())
      return TableAccessor();
    return TableAccessor(add_syllable(index_code_, syllable_id), &node->entries,
                         credibility, quality_len);
  } else if (level_ == 3) {
    if (!lv4_index_)
      return TableAccessor();
    return TableAccessor(index_code_, lv4_index_, credibility, quality_len);
  }
  return TableAccessor();
}

// string Table::GetString_v1(const table::StringType& x) {
//  return x.str().c_str();
// }

// bool Table::AddString_v1(const string& src, table::StringType* dest,
//                          double /*weight*/) {
//   return CopyString(src, &dest->str());
// }

string Table::GetString(const table::StringType& x) {
  return string_table_->GetString(x.str_id());
}

bool Table::AddString(const string& src,
                      table::StringType* dest,
                      double weight) {
  string_table_builder_->Add(src, weight, &dest->str_id());
  return true;
}

bool Table::AddString(std::string_view src,
                      table::StringType* dest,
                      double weight) {
  string_table_builder_->AddView(src, weight, &dest->str_id());
  return true;
}

bool Table::OnBuildStart() {
  string_table_builder_ = std::make_unique<StringTableBuilder>();
  return true;
}

bool Table::OnBuildFinish() {
  string_table_builder_->Build();
  // saving string table image
  size_t image_size = string_table_builder_->BinarySize();
  char* image = AllocateAlignedBytes(image_size, StringTable::kImageAlignment);
  if (!image) {
    LOG(ERROR) << "Error creating string table image.";
    return false;
  }
  string_table_builder_->Dump(image, image_size);
  metadata_->string_table = image;
  metadata_->string_table_size = image_size;
  string_table_builder_.reset();
  return true;
}

bool Table::OnLoad() {
  string_table_ = std::make_unique<StringTable>(metadata_->string_table.get(),
                                                metadata_->string_table_size);
  return true;
}

Table::Table(const path& file_path) : MappedFile(file_path) {}

Table::~Table() = default;

bool Table::Load() {
  LOG(INFO) << "loading table file: " << file_path();

  if (IsOpen())
    Close();

  if (!OpenReadOnly()) {
    LOG(ERROR) << "Error opening table file '" << file_path() << "'.";
    return false;
  }

  metadata_ = Find<table::Metadata>(0);
  if (!metadata_) {
    LOG(ERROR) << "metadata not found.";
    Close();
    return false;
  }
  if (strncmp(metadata_->format, kTableFormatPrefix, kTableFormatPrefixLen) !=
      0) {
    LOG(ERROR) << "invalid metadata.";
    Close();
    return false;
  }
  // Controlled metadata format field.
  const char* format_str = &metadata_->format[kTableFormatPrefixLen];
  char* format_end = nullptr;
  double format_version = std::strtod(format_str, &format_end);
  if (format_end == format_str) {
    LOG(ERROR) << "invalid table format version.";
    Close();
    return false;
  }
  if (format_version < kTableFormatLowestCompatible - DBL_EPSILON) {
    LOG(ERROR) << "table format version " << format_version
               << " is no longer supported. please upgrade to version "
               << kTableFormatLatest;
    return false;
  }

  syllabary_ = metadata_->syllabary.get();
  if (!syllabary_) {
    LOG(ERROR) << "syllabary not found.";
    Close();
    return false;
  }
  index_ = metadata_->index.get();
  if (!index_) {
    LOG(ERROR) << "table index not found.";
    Close();
    return false;
  }

  return OnLoad();
}

bool Table::Save() {
  LOG(INFO) << "saving table file: " << file_path();

  if (!index_) {
    LOG(ERROR) << "the table has not been constructed!";
    return false;
  }

  // The string table is built here, after the caller has had a chance to
  // release whatever the index was built from.
  if (string_table_builder_ && !FinishBuild())
    return false;
  return ShrinkToFit();
}

uint32_t Table::dict_file_checksum() const {
  return metadata_ ? metadata_->dict_file_checksum : 0;
}

bool Table::BeginBuild(const Syllabary& syllabary,
                       size_t num_entries,
                       uint32_t dict_file_checksum) {
  const size_t kReservedSize = 4096;
  const size_t num_syllables = syllabary.size();
  const size_t estimated_file_size =
      kReservedSize + 32 * num_syllables + 64 * num_entries;
  LOG(INFO) << "building table.";
  LOG(INFO) << "num syllables: " << num_syllables;
  LOG(INFO) << "num entries: " << num_entries;
  LOG(INFO) << "estimated file size: " << estimated_file_size;
  if (!Create(estimated_file_size)) {
    LOG(ERROR) << "Error creating table file '" << file_path() << "'.";
    return false;
  }

  LOG(INFO) << "creating metadata.";
  metadata_ = Allocate<table::Metadata>();
  if (!metadata_) {
    LOG(ERROR) << "Error creating metadata in file '" << file_path() << "'.";
    return false;
  }
  metadata_->dict_file_checksum = dict_file_checksum;
  metadata_->num_syllables = num_syllables;
  metadata_->num_entries = num_entries;
  if (!OnBuildStart())
    return false;

  LOG(INFO) << "creating syllabary.";
  syllabary_ = CreateArray<table::StringType>(num_syllables);
  if (!syllabary_) {
    LOG(ERROR) << "Error creating syllabary.";
    return false;
  }
  size_t syllable_id = 0;
  for (const string& syllable : syllabary)
    AddString(syllable, &syllabary_->at[syllable_id++], 0.0);
  metadata_->syllabary = syllabary_;
  return true;
}

bool Table::FinishBuild() {
  if (!OnBuildFinish())
    return false;

  // at last, complete the metadata
  std::strncpy(metadata_->format, kTableFormatLatest,
               table::Metadata::kFormatMaxLength);
  return true;
}

bool Table::Build(const Syllabary& syllabary,
                  Vocabulary& vocabulary,
                  size_t num_entries,
                  uint32_t dict_file_checksum,
                  bool release_vocabulary,
                  const std::function<bool()>& on_vocabulary_indexed) {
  const size_t num_syllables = syllabary.size();
  if (!BeginBuild(syllabary, num_entries, dict_file_checksum))
    return false;

  // Compatibility path: keep the Vocabulary API, but build through the single
  // compact index implementation.
  CompactVocabulary compact;
  if (!ConvertVocabulary(vocabulary, &compact)) {
    LOG(ERROR) << "Error converting vocabulary to compact form.";
    return false;
  }

  if (!ValidateCompactVocabulary(compact)) {
    LOG(ERROR) << "Error validating the converted vocabulary.";
    return false;
  }

  LOG(INFO) << "creating table index.";
  index_ = BuildIndex(compact, num_syllables);
  if (!index_) {
    LOG(ERROR) << "Error creating table index.";
    return false;
  }
  metadata_->index = index_;

  // Callers may still read the vocabulary from the callback; the string table
  // is built later, in Save().
  if (on_vocabulary_indexed && !on_vocabulary_indexed())
    return false;
  if (release_vocabulary)
    vocabulary.clear();

  return true;
}

bool Table::Build(const Syllabary& syllabary,
                  const CompactVocabulary& entries,
                  size_t num_entries,
                  uint32_t dict_file_checksum) {
  if (!ValidateCompactVocabulary(entries))
    return false;
  const size_t num_syllables = syllabary.size();
  if (!BeginBuild(syllabary, num_entries, dict_file_checksum))
    return false;

  LOG(INFO) << "creating table index.";
  index_ = BuildIndex(entries, num_syllables);
  if (!index_) {
    LOG(ERROR) << "Error creating table index.";
    return false;
  }
  metadata_->index = index_;
  return true;
}

table::Index* Table::BuildIndex(const CompactVocabulary& entries,
                                size_t num_syllables) {
  return reinterpret_cast<table::Index*>(
      BuildHeadIndex(entries, num_syllables));
}

table::HeadIndex* Table::BuildHeadIndex(const CompactVocabulary& entries,
                                        size_t num_syllables) {
  auto* index = CreateArray<table::HeadIndexNode>(num_syllables);
  if (!index)
    return nullptr;

  size_t begin = 0;
  while (begin < entries.entries.size()) {
    const auto& first = entries.entries[begin];
    const SyllableId syllable_id = entries.codes[first.code_offset];
    if (syllable_id < 0 || static_cast<size_t>(syllable_id) >= num_syllables) {
      LOG(ERROR) << "invalid syllable id in compact vocabulary: "
                 << syllable_id;
      return nullptr;
    }

    size_t group_end = begin + 1;
    while (group_end < entries.entries.size() &&
           entries.codes[entries.entries[group_end].code_offset] ==
               syllable_id) {
      ++group_end;
    }

    size_t exact_end = begin;
    while (exact_end < group_end &&
           entries.entries[exact_end].code_length == 1) {
      ++exact_end;
    }

    auto& node = index->at[syllable_id];
    if (!BuildEntryList(entries, begin, exact_end, &node.entries))
      return nullptr;
    if (exact_end < group_end) {
      auto* next_level = BuildTrunkIndex(entries, exact_end, group_end, 1);
      if (!next_level)
        return nullptr;
      node.next_level = reinterpret_cast<table::PhraseIndex*>(next_level);
    }
    begin = group_end;
  }
  return index;
}

table::TrunkIndex* Table::BuildTrunkIndex(const CompactVocabulary& entries,
                                          size_t begin,
                                          size_t end,
                                          size_t depth) {
  if (begin >= end) {
    LOG(ERROR) << "empty range for compact table trunk.";
    return nullptr;
  }

  size_t num_groups = 0;
  for (size_t i = begin; i < end;) {
    const auto& entry = entries.entries[i];
    if (entry.code_length <= depth) {
      LOG(ERROR) << "code too short in compact vocabulary.";
      return nullptr;
    }
    const SyllableId key = entries.codes[entry.code_offset + depth];
    ++num_groups;
    ++i;
    while (i < end) {
      const auto& next = entries.entries[i];
      if (next.code_length <= depth ||
          entries.codes[next.code_offset + depth] != key) {
        break;
      }
      ++i;
    }
  }

  auto* index = CreateArray<table::TrunkIndexNode>(num_groups);
  if (!index)
    return nullptr;

  size_t count = 0;
  for (size_t group_begin = begin; group_begin < end;) {
    const auto& first = entries.entries[group_begin];
    const SyllableId key = entries.codes[first.code_offset + depth];

    size_t group_end = group_begin + 1;
    while (group_end < end) {
      const auto& entry = entries.entries[group_end];
      if (entry.code_length <= depth ||
          entries.codes[entry.code_offset + depth] != key) {
        break;
      }
      ++group_end;
    }

    size_t exact_end = group_begin;
    while (exact_end < group_end &&
           entries.entries[exact_end].code_length == depth + 1) {
      ++exact_end;
    }

    auto& node = index->at[count++];
    node.key = key;
    if (!BuildEntryList(entries, group_begin, exact_end, &node.entries))
      return nullptr;
    if (exact_end < group_end) {
      if (depth + 1 < Code::kIndexCodeMaxLength) {
        auto* next_level =
            BuildTrunkIndex(entries, exact_end, group_end, depth + 1);
        if (!next_level)
          return nullptr;
        node.next_level = reinterpret_cast<table::PhraseIndex*>(next_level);
      } else {
        auto* tail = BuildTailIndex(entries, exact_end, group_end);
        if (!tail)
          return nullptr;
        node.next_level = reinterpret_cast<table::PhraseIndex*>(tail);
      }
    }
    group_begin = group_end;
  }
  return index;
}

table::TailIndex* Table::BuildTailIndex(const CompactVocabulary& entries,
                                        size_t begin,
                                        size_t end) {
  if (begin >= end) {
    LOG(ERROR) << "empty range for compact table tail.";
    return nullptr;
  }

  auto* index = CreateArray<table::LongEntry>(end - begin);
  if (!index)
    return nullptr;

  for (size_t i = begin; i < end; ++i) {
    const auto& src = entries.entries[i];
    if (src.code_length <= Code::kIndexCodeMaxLength) {
      LOG(ERROR) << "code too short for table tail.";
      return nullptr;
    }
    auto& dest = index->at[i - begin];
    const size_t extra_code_length =
        src.code_length - Code::kIndexCodeMaxLength;
    dest.extra_code.size = extra_code_length;
    dest.extra_code.at = Allocate<SyllableId>(extra_code_length);
    if (!dest.extra_code.at) {
      LOG(ERROR) << "Error creating code sequence; file size: " << file_size();
      return nullptr;
    }
    std::copy(
        entries.codes.begin() + src.code_offset + Code::kIndexCodeMaxLength,
        entries.codes.begin() + src.code_offset + src.code_length,
        dest.extra_code.begin());
    if (!BuildEntry(entries, src, &dest.entry))
      return nullptr;
  }
  return index;
}

bool Table::BuildEntryList(const CompactVocabulary& src,
                           size_t begin,
                           size_t end,
                           List<table::Entry>* dest) {
  if (!dest || begin > end || end > src.entries.size())
    return false;
  dest->size = end - begin;
  // Allocate even for an empty range to keep the legacy table layout.
  dest->at = Allocate<table::Entry>(dest->size);
  if (!dest->at) {
    LOG(ERROR) << "Error creating table entries; file size: " << file_size();
    return false;
  }
  for (size_t i = begin; i < end; ++i) {
    if (!BuildEntry(src, src.entries[i], &dest->at[i - begin]))
      return false;
  }
  return true;
}

bool Table::BuildEntry(const CompactVocabulary& src,
                       const CompactEntry& entry,
                       table::Entry* dest) {
  if (!dest)
    return false;
  if (!AddString(src.text_of(entry), &dest->text, entry.weight)) {
    LOG(ERROR) << "Error creating table entry; file size: " << file_size();
    return false;
  }
  dest->weight = static_cast<table::Weight>(entry.weight);
  return true;
}

bool Table::GetSyllabary(Syllabary* result) {
  if (!result || !syllabary_)
    return false;
  for (size_t i = 0; i < syllabary_->size; ++i) {
    result->insert(GetSyllableById(static_cast<SyllableId>(i)));
  }
  return true;
}
string Table::GetSyllableById(SyllableId syllable_id) {
  if (!syllabary_ || syllable_id < 0 ||
      syllable_id >= static_cast<SyllableId>(syllabary_->size))
    return string();
  return GetString(syllabary_->at[syllable_id]);
}

TableAccessor Table::QueryWords(SyllableId syllable_id) {
  TableQuery query(index_);
  return query.Access(syllable_id);
}

TableAccessor Table::QueryPhrases(const Code& code) {
  if (code.empty())
    return TableAccessor();
  TableQuery query(index_);
  for (size_t i = 0; i < Code::kIndexCodeMaxLength; ++i) {
    if (code.size() == i + 1)
      return query.Access(code[i]);
    if (!query.Advance(code[i]))
      return TableAccessor();
  }
  return query.Access(-1);
}

// log(0.05) ≈ -3.0
const double kPenaltyForAmbiguousSyllable = -2.995732274;

bool Table::Query(const SyllableGraph& syll_graph,
                  size_t start_pos,
                  TableQueryResult* result) {
  if (!result || !index_ || start_pos >= syll_graph.interpreted_length)
    return false;
  result->clear();
  std::queue<pair<size_t, TableQuery>> q;
  TableQuery initial_state(index_);
  q.push({start_pos, initial_state});
  while (!q.empty()) {
    size_t current_pos = q.front().first;
    TableQuery query(q.front().second);
    q.pop();
    auto index = syll_graph.indices.find(current_pos);
    if (index == syll_graph.indices.end()) {
      continue;
    }
    if (query.level() == Code::kIndexCodeMaxLength) {
      TableAccessor accessor(query.Access(-1));
      if (!accessor.exhausted()) {
        (*result)[current_pos].push_back(accessor);
      }
      continue;
    }
    for (const auto& spellings : index->second) {
      SyllableId syll_id = spellings.first;
      for (const auto* props : spellings.second) {
        size_t end_pos = props->end_pos;

        double penalty = 0.0;
        if (false) {
          size_t last_pos = query.last_pos();
          if (props->ambiguous_source_positions.count(last_pos)) {
            penalty = kPenaltyForAmbiguousSyllable;
            DLOG(INFO) << "conditional penalty applied: ambiguous path ["
                       << last_pos << ", " << end_pos << ")";
          }
        }
        double next_credibility = props->credibility + penalty;

        // 全碼匹配長度積分
        bool is_normal_spelling = props->type == kNormalSpelling;
        double delta_quality_len =
            (is_normal_spelling ? 1.0 : 0.0) * (end_pos - current_pos);
        TableAccessor accessor =
            query.Access(syll_id, next_credibility, delta_quality_len);
        if (!accessor.exhausted()) {
          (*result)[end_pos].push_back(accessor);
        }
        if (end_pos < syll_graph.interpreted_length &&
            query.Advance(syll_id, next_credibility, delta_quality_len,
                          current_pos)) {
          q.push({end_pos, query});
          query.Backdate();
        }
      }
    }
  }
  return !result->empty();
}

string Table::GetEntryText(const table::Entry& entry) {
  return GetString(entry.text);
}

}  // namespace rime
