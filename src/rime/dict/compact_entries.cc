//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <limits>

#include <rime/dict/compact_entries.h>

namespace rime {

RIME_DLL bool AppendCompactEntry(std::string_view text,
                                 const SyllableId* code,
                                 size_t code_length,
                                 double weight,
                                 CompactVocabulary* dest) {
  if (!dest || !code || code_length == 0) {
    LOG(ERROR) << "empty code in compact vocabulary entry.";
    return false;
  }
  constexpr size_t kMaxOffset = (std::numeric_limits<uint32_t>::max)();
  const size_t text_offset = dest->text.size();
  const size_t code_offset = dest->codes.size();
  if (text.size() > kMaxOffset || code_length > kMaxOffset ||
      text_offset > kMaxOffset || code_offset > kMaxOffset) {
    LOG(ERROR) << "dictionary entry is too large for the compact build.";
    return false;
  }

  CompactEntry entry;
  entry.text_offset = static_cast<uint32_t>(text_offset);
  entry.text_length = static_cast<uint32_t>(text.size());
  entry.code_offset = static_cast<uint32_t>(code_offset);
  entry.code_length = static_cast<uint32_t>(code_length);
  entry.weight = weight;
  dest->text.append(text.data(), text.size());
  dest->codes.insert(dest->codes.end(), code, code + code_length);
  dest->entries.push_back(entry);
  return true;
}

bool ValidateCompactVocabulary(const CompactVocabulary& vocabulary) {
  for (size_t i = 0; i < vocabulary.entries.size(); ++i) {
    const CompactEntry& entry = vocabulary.entries[i];
    if (entry.code_length == 0 || entry.code_offset > vocabulary.codes.size() ||
        entry.code_length > vocabulary.codes.size() - entry.code_offset ||
        entry.text_offset > vocabulary.text.size() ||
        entry.text_length > vocabulary.text.size() - entry.text_offset) {
      LOG(ERROR) << "compact vocabulary entry " << i << " is out of bounds.";
      return false;
    }
  }
  return true;
}

}  // namespace rime
