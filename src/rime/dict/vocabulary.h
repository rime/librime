//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_VOCABULARY_H_
#define RIME_VOCABULARY_H_

#include <stdint.h>
#include <string_view>

#include <rime/common.h>
#include <rime_api.h>

namespace rime {

using Syllabary = set<string>;

using SyllableId = int32_t;

class Code : public vector<SyllableId> {
 public:
  Code() = default;
  Code(const Code::const_iterator& begin, const Code::const_iterator& end)
      : vector<SyllableId>(begin, end) {}

  static constexpr size_t kIndexCodeMaxLength = 3;

  bool operator<(const Code& other) const;
  bool operator==(const Code& other) const;

  void CreateIndex(Code* index_code);

  string ToString() const;
};

struct DictEntry {
  string text;
  string comment;
  string preedit;
  Code code;           // multi-syllable code from prism
  string custom_code;  // user defined code
  double weight = 0.0;
  // 全碼匹配長度積分，記錄該詞條對應的路徑中，屬於「全拼」部分的字符總長度
  double quality_len = 0.0;
  int commit_count = 0;
  unsigned int remaining_code_length = 0;
  unsigned int matching_code_size = 0;

  DictEntry() = default;
  bool IsExactMatch() const {
    return matching_code_size == 0 ||
           static_cast<size_t>(matching_code_size) == code.size();
  }
  bool IsPredictiveMatch() const {
    return matching_code_size != 0 &&
           static_cast<size_t>(matching_code_size) < code.size();
  }
  bool operator<(const DictEntry& other) const;
};

class DictEntryList : public vector<of<DictEntry>> {
 public:
  void Sort();
  void SortRange(size_t start, size_t count);
};

using DictEntryFilter = function<bool(an<DictEntry> entry)>;

class RIME_DLL DictEntryFilterBinder {
 public:
  virtual ~DictEntryFilterBinder() = default;
  virtual void AddFilter(DictEntryFilter filter);

 protected:
  DictEntryFilter filter_;
};

// Build-time compact vocabulary, shared by single-syllable and multi-syllable
// dictionaries. A single-syllable dictionary is simply the case where every
// code is one syllable long.
//
// Entries must be ordered by their table index code (the first
// Code::kIndexCodeMaxLength syllables) and then by homophone order: the table
// index is built by scanning contiguous ranges.
struct Vocabulary {
  // Build-time representation of one dictionary entry.
  //
  // Text and codes live in blobs owned by Vocabulary, so an entry only holds
  // offsets. Both offsets are 32-bit, which bounds one compile to 4 GiB of
  // entry text and 4 billion syllables.
  struct Entry {
    uint32_t text_offset = 0;
    uint32_t text_length = 0;
    uint32_t code_offset = 0;
    uint32_t code_length = 0;
    double weight = 0.0;
  };

  string text;
  vector<SyllableId> codes;
  vector<Entry> entries;

  std::string_view text_of(const Entry& entry) const {
    return std::string_view(text.data() + entry.text_offset, entry.text_length);
  }

  const SyllableId* code_of(const Entry& entry) const {
    return codes.data() + entry.code_offset;
  }

  // Appends one entry. Fails when the blobs outgrow the 32-bit offsets, or when
  // the code is empty.
  RIME_DLL bool AddEntry(std::string_view entry_text,
                         const SyllableId* code,
                         size_t code_length,
                         double weight);

  // Checks that every entry points inside the text and code blobs.
  bool Validate() const;
};

// word -> { code, ... }
using ReverseLookupTable =
    hash_map<string, set<string>, StringHash, std::equal_to<>>;

}  // namespace rime

#endif  // RIME_VOCABULARY_H_
