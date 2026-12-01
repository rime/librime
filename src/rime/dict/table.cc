//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-02 GONG Chen <chen.sst@gmail.com>
//
#include <cfloat>
#include <cstring>
#include <algorithm>
#include <queue>
#include <utility>
#include <rime/common.h>
#include <rime/algo/syllabifier.h>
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
    return NULL;
  if (entries_)
    return &entries_[cursor_];
  else
    return &long_entries_[cursor_].entry;
}

const table::Code* TableAccessor::extra_code() const {
  if (!long_entries_ || cursor_ >= size_)
    return NULL;
  return &long_entries_[cursor_].extra_code;
}

Code TableAccessor::code() const {
  auto extra = extra_code();
  if (!extra) {
    return index_code();
  }
  Code code(index_code());
  for (auto p = extra->begin(); p != extra->end(); ++p) {
    code.push_back(*p);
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
  auto* next = FindNext(syllable_id);
  if (!next) {
    return false;
  }
  AdvanceTo(*next, syllable_id, credibility, quality_len, last_pos);
  return true;
}

void TableQuery::AdvanceTo(table::PhraseIndex& next,
                           SyllableId syllable_id,
                           double credibility,
                           double quality_len,
                           size_t last_pos) {
  if (level_ == 0)
    lv2_index_ = &next.trunk();
  else if (level_ == 1)
    lv3_index_ = &next.trunk();
  else
    lv4_index_ = &next.tail();
  index_code_[level_] = syllable_id;
  credibility_[level_] = credibility_sum() + credibility;
  quality_len_[level_] = quality_len_sum() + quality_len;
  last_pos_[level_] = last_pos;
  ++level_;
}

bool TableQuery::Backdate() {
  if (level_ == 0)
    return false;
  --level_;
  return true;
}

void TableQuery::Reset() {
  level_ = 0;
}

Code TableQuery::IndexCode(SyllableId next) const {
  Code code;
  code.reserve(level_ + (next >= 0));
  code.insert(code.end(), index_code_.begin(), index_code_.begin() + level_);
  if (next >= 0)
    code.push_back(next);
  return code;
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
  auto it = std::lower_bound(first, last, target, node_less);
  return it == last || key < it->key ? last : it;
}

table::PhraseIndex* TableQuery::FindNext(SyllableId syllable_id) const {
  if (level_ == 0) {
    if (!lv1_index_ || syllable_id < 0 ||
        syllable_id >= static_cast<SyllableId>(lv1_index_->size))
      return nullptr;
    return lv1_index_->at[syllable_id].next_level.get();
  }
  if (level_ >= Code::kIndexCodeMaxLength)
    return nullptr;
  auto* index = level_ == 1 ? lv2_index_ : lv3_index_;
  if (!index)
    return nullptr;
  const auto* node = find_node(index->begin(), index->end(), syllable_id);
  return node == index->end() ? nullptr : node->next_level.get();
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
    auto node = &lv1_index_->at[syllable_id];
    return TableAccessor(IndexCode(syllable_id), &node->entries, credibility,
                         quality_len);
  } else if (level_ == 1 || level_ == 2) {
    auto index = (level_ == 1) ? lv2_index_ : lv3_index_;
    if (!index)
      return TableAccessor();
    auto node = find_node(index->begin(), index->end(), syllable_id);
    if (node == index->end())
      return TableAccessor();
    return TableAccessor(IndexCode(syllable_id), &node->entries, credibility,
                         quality_len);
  } else if (level_ == 3) {
    if (!lv4_index_)
      return TableAccessor();
    return TableAccessor(IndexCode(), lv4_index_, credibility, quality_len);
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
  string_table_builder_.reset(new StringTableBuilder);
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
  string_table_.reset(new StringTable(metadata_->string_table.get(),
                                      metadata_->string_table_size));
  return true;
}

Table::Table(const path& file_path) : MappedFile(file_path) {}

Table::~Table() {}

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
  if (strncmp(metadata_->format, kTableFormatPrefix, kTableFormatPrefixLen)) {
    LOG(ERROR) << "invalid metadata.";
    Close();
    return false;
  }
  double format_version = atof(&metadata_->format[kTableFormatPrefixLen]);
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

  LOG(INFO) << "creating table index.";
  index_ = BuildIndex(vocabulary, num_syllables);
  if (!index_) {
    LOG(ERROR) << "Error creating table index.";
    return false;
  }
  metadata_->index = index_;

  // The index keeps only syllable ids, so callers may extract data that still
  // needs the vocabulary and then release it before building the string table.
  if (on_vocabulary_indexed && !on_vocabulary_indexed())
    return false;
  if (release_vocabulary)
    vocabulary.clear();

  return FinishBuild();
}

bool Table::Build(const Syllabary& syllabary,
                  const CompactDictEntryList& entries,
                  size_t num_entries,
                  uint32_t dict_file_checksum) {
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

  return FinishBuild();
}

table::Index* Table::BuildIndex(const Vocabulary& vocabulary,
                                size_t num_syllables) {
  return reinterpret_cast<table::Index*>(
      BuildHeadIndex(vocabulary, num_syllables));
}

table::Index* Table::BuildIndex(const CompactDictEntryList& entries,
                                size_t num_syllables) {
  auto index = CreateArray<table::HeadIndexNode>(num_syllables);
  if (!index || entries.page_offsets.size() != num_syllables + 1)
    return NULL;
  for (size_t syllable_id = 0; syllable_id < num_syllables; ++syllable_id) {
    auto& node(index->at[syllable_id]);
    if (!BuildEntryList(entries, entries.page_offsets[syllable_id],
                        entries.page_offsets[syllable_id + 1], &node.entries))
      return NULL;
  }
  return reinterpret_cast<table::Index*>(index);
}

table::HeadIndex* Table::BuildHeadIndex(const Vocabulary& vocabulary,
                                        size_t num_syllables) {
  auto index = CreateArray<table::HeadIndexNode>(num_syllables);
  if (!index) {
    return NULL;
  }
  for (const auto& v : vocabulary) {
    int syllable_id = v.first;
    auto& node(index->at[syllable_id]);
    const auto& entries(v.second.entries);
    if (!BuildEntryList(entries, &node.entries)) {
      return NULL;
    }
    if (v.second.next_level) {
      Code code;
      code.push_back(syllable_id);
      auto next_level_index = BuildTrunkIndex(code, *v.second.next_level);
      if (!next_level_index) {
        return NULL;
      }
      node.next_level = reinterpret_cast<table::PhraseIndex*>(next_level_index);
    }
  }
  return index;
}

table::TrunkIndex* Table::BuildTrunkIndex(const Code& prefix,
                                          const Vocabulary& vocabulary) {
  auto index = CreateArray<table::TrunkIndexNode>(vocabulary.size());
  if (!index) {
    return NULL;
  }
  size_t count = 0;
  for (const auto& v : vocabulary) {
    int syllable_id = v.first;
    auto& node(index->at[count++]);
    node.key = syllable_id;
    const auto& entries(v.second.entries);
    if (!BuildEntryList(entries, &node.entries)) {
      return NULL;
    }
    if (v.second.next_level) {
      Code code(prefix);
      code.push_back(syllable_id);
      if (code.size() < Code::kIndexCodeMaxLength) {
        auto next_level_index = BuildTrunkIndex(code, *v.second.next_level);
        if (!next_level_index) {
          return NULL;
        }
        node.next_level =
            reinterpret_cast<table::PhraseIndex*>(next_level_index);
      } else {
        auto tail_index = BuildTailIndex(code, *v.second.next_level);
        if (!tail_index) {
          return NULL;
        }
        node.next_level = reinterpret_cast<table::PhraseIndex*>(tail_index);
      }
    }
  }
  return index;
}

table::TailIndex* Table::BuildTailIndex(const Code&,
                                        const Vocabulary& vocabulary) {
  if (vocabulary.find(-1) == vocabulary.end()) {
    return NULL;
  }
  const auto& page(vocabulary.find(-1)->second);
  DLOG(INFO) << "page size: " << page.entries.size();
  auto index = CreateArray<table::LongEntry>(page.entries.size());
  if (!index) {
    return NULL;
  }
  size_t count = 0;
  for (const auto& src : page.entries) {
    DLOG(INFO) << "count: " << count;
    DLOG(INFO) << "entry: " << src.text;
    auto& dest(index->at[count++]);
    size_t extra_code_length = src.code.size() - Code::kIndexCodeMaxLength;
    DLOG(INFO) << "extra code length: " << extra_code_length;
    dest.extra_code.size = extra_code_length;
    dest.extra_code.at = Allocate<SyllableId>(extra_code_length);
    if (!dest.extra_code.at) {
      LOG(ERROR) << "Error creating code sequence; file size: " << file_size();
      return NULL;
    }
    std::copy(src.code.begin() + Code::kIndexCodeMaxLength, src.code.end(),
              dest.extra_code.begin());
    BuildEntry(src, &dest.entry);
  }
  return index;
}

Array<table::Entry>* Table::BuildEntryArray(const ShortDictEntryList& entries) {
  auto array = CreateArray<table::Entry>(entries.size());
  if (!array) {
    return NULL;
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    if (!BuildEntry(entries[i], &array->at[i])) {
      return NULL;
    }
  }
  return array;
}

bool Table::BuildEntryList(const ShortDictEntryList& src,
                           List<table::Entry>* dest) {
  if (!dest)
    return false;
  dest->size = src.size();
  dest->at = Allocate<table::Entry>(src.size());
  if (!dest->at) {
    LOG(ERROR) << "Error creating table entries; file size: " << file_size();
    return false;
  }
  size_t i = 0;
  for (auto d = src.begin(); d != src.end(); ++d, ++i) {
    if (!BuildEntry(*d, &dest->at[i]))
      return false;
  }
  return true;
}

bool Table::BuildEntryList(const CompactDictEntryList& src,
                           size_t begin,
                           size_t end,
                           List<table::Entry>* dest) {
  if (!dest || begin > end || end > src.entries.size())
    return false;
  dest->size = end - begin;
  if (begin == end) {
    dest->at = nullptr;
    return true;
  }
  dest->at = Allocate<table::Entry>(dest->size);
  if (!dest->at) {
    LOG(ERROR) << "Error creating table entries; file size: " << file_size();
    return false;
  }
  for (size_t i = begin; i < end; ++i) {
    const auto& entry = src.entries[i];
    if (!AddString(src.text_of(entry), &dest->at[i - begin].text, entry.weight))
      return false;
    dest->at[i - begin].weight = static_cast<table::Weight>(entry.weight);
  }
  return true;
}

bool Table::BuildEntry(const ShortDictEntry& dict_entry, table::Entry* entry) {
  if (!entry)
    return false;
  if (!AddString(dict_entry.text, &entry->text, dict_entry.weight)) {
    LOG(ERROR) << "Error creating table entry '" << dict_entry.text
               << "'; file size: " << file_size();
    return false;
  }
  entry->weight = static_cast<table::Weight>(dict_entry.weight);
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
    TableQuery query = q.front().second;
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
    auto visit = [&](SyllableId id, const SpellingPropertiesList& spellings,
                     const List<table::Entry>& entries,
                     table::PhraseIndex* next_index) {
      const bool has_entries = entries.size && entries.at;
      if (!has_entries && !next_index)
        return;
      for (const auto* props : spellings) {
        const auto end_pos = props->end_pos;
        double penalty = 0.0;
        if (false) {
          const auto last_pos = query.last_pos();
          if (props->ambiguous_source_positions.count(last_pos)) {
            penalty = kPenaltyForAmbiguousSyllable;
            DLOG(INFO) << "conditional penalty applied: ambiguous path ["
                       << last_pos << ", " << end_pos << ")";
          }
        }
        const double credibility = props->credibility + penalty;
        const double quality_len =
            props->type == kNormalSpelling ? end_pos - current_pos : 0.0;
        if (has_entries) {
          TableAccessor accessor(query.IndexCode(id), &entries,
                                 query.credibility_sum() + credibility,
                                 query.quality_len_sum() + quality_len);
          (*result)[end_pos].push_back(std::move(accessor));
        }
        if (!next_index || end_pos >= syll_graph.interpreted_length)
          continue;
        query.AdvanceTo(*next_index, id, credibility, quality_len, current_pos);
        q.push({end_pos, query});
        query.Backdate();
      }
    };
    // Visit the intersection in ascending syllable ID order.
    const auto& spellings = index->second;
    if (query.level() == 0) {
      for (const auto& [id, options] : spellings) {
        if (id < 0 || static_cast<size_t>(id) >= index_->size)
          continue;
        const auto& node = index_->at[id];
        visit(id, options, node.entries, node.next_level.get());
      }
      continue;
    }
    auto* trunk = query.level() == 1 ? query.lv2_index_ : query.lv3_index_;
    if (!trunk)
      continue;
    if (trunk->size < spellings.size()) {
      for (const auto& node : *trunk) {
        auto spelling = spellings.find(node.key);
        if (spelling != spellings.end())
          visit(node.key, spelling->second, node.entries,
                node.next_level.get());
      }
    } else {
      auto* node = trunk->begin();
      for (const auto& [id, options] : spellings) {
        node = std::lower_bound(
            node, trunk->end(), id,
            [](const auto& child, auto key) { return child.key < key; });
        if (node == trunk->end())
          break;
        if (node->key == id)
          visit(id, options, node->entries, node->next_level.get());
      }
    }
  }
  return !result->empty();
}

string Table::GetEntryText(const table::Entry& entry) {
  return GetString(entry.text);
}

}  // namespace rime
