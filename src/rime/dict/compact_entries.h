//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Temporary compact data used while compiling dictionaries.
//
#ifndef RIME_COMPACT_ENTRIES_H_
#define RIME_COMPACT_ENTRIES_H_

#include <cstdint>
#include <string_view>

#include <rime/common.h>
#include <rime/dict/vocabulary.h>

namespace rime {

// Build-time representation of one dictionary entry.
//
// Text and codes live in blobs owned by CompactVocabulary, so an entry only
// holds offsets. Both offsets are 32-bit, which bounds one compile to 4 GiB of
// entry text and 4 billion syllables.
struct CompactEntry {
  uint32_t text_offset = 0;
  uint32_t text_length = 0;
  uint32_t code_offset = 0;
  uint32_t code_length = 0;
  double weight = 0.0;
};

// Compact build-time vocabulary, shared by single-syllable and multi-syllable
// dictionaries. A single-syllable dictionary is simply the case where every
// code is one syllable long.
//
// Entries must be ordered by their table index code (the first
// Code::kIndexCodeMaxLength syllables) and then by homophone order: the table
// index is built by scanning contiguous ranges.
struct CompactVocabulary {
  string text;
  vector<SyllableId> codes;
  vector<CompactEntry> entries;

  std::string_view text_of(const CompactEntry& entry) const {
    return std::string_view(text.data() + entry.text_offset, entry.text_length);
  }

  const SyllableId* code_of(const CompactEntry& entry) const {
    return codes.data() + entry.code_offset;
  }
};

// Appends one entry to the vocabulary. Fails when the blobs outgrow the 32-bit
// offsets, or when the code is empty.
bool AppendCompactEntry(std::string_view text,
                        const SyllableId* code,
                        size_t code_length,
                        double weight,
                        CompactVocabulary* dest);

// Converts a legacy paged vocabulary into a compact one.
bool ConvertVocabulary(const Vocabulary& vocabulary, CompactVocabulary* dest);

// Checks that every entry points inside the text and code blobs.
bool ValidateCompactVocabulary(const CompactVocabulary& vocabulary);

}  // namespace rime

#endif  // RIME_COMPACT_ENTRIES_H_
