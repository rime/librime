//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <limits>

#include <rime/dict/compact_entries.h>

namespace rime {

bool AppendCompactEntry(std::string_view text,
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

namespace {

bool AppendVocabularyEntries(const Code& code,
                             const ShortDictEntryList& entries,
                             CompactVocabulary* dest) {
  for (const auto& entry : entries) {
    if (!AppendCompactEntry(entry.text, code.data(), code.size(), entry.weight,
                            dest)) {
      return false;
    }
  }
  return true;
}

// Walks the paged vocabulary, deriving the code of each entry from the page it
// belongs to, the way the paged table builders used to. Only tail entries keep
// a code of their own, for the syllables past the index code.
bool ConvertVocabularyLevel(const Vocabulary& vocabulary,
                            Code* code,
                            size_t depth,
                            CompactVocabulary* dest) {
  for (const auto& page : vocabulary) {
    code->push_back(page.first);
    if (!AppendVocabularyEntries(*code, page.second.entries, dest))
      return false;
    if (page.second.next_level) {
      if (depth + 1 < Code::kIndexCodeMaxLength) {
        if (!ConvertVocabularyLevel(*page.second.next_level, code, depth + 1,
                                    dest)) {
          return false;
        }
      } else {
        auto tail = page.second.next_level->find(-1);
        if (tail == page.second.next_level->end()) {
          LOG(ERROR) << "missing tail page in vocabulary.";
          return false;
        }
        Code full_code(*code);
        for (const auto& entry : tail->second.entries) {
          full_code.resize(code->size());
          if (entry.code.size() > Code::kIndexCodeMaxLength) {
            full_code.insert(full_code.end(),
                             entry.code.begin() + Code::kIndexCodeMaxLength,
                             entry.code.end());
          }
          if (!AppendCompactEntry(entry.text, full_code.data(),
                                  full_code.size(), entry.weight, dest)) {
            return false;
          }
        }
      }
    }
    code->pop_back();
  }
  return true;
}

}  // namespace

bool ConvertVocabulary(const Vocabulary& vocabulary, CompactVocabulary* dest) {
  if (!dest)
    return false;
  Code code;
  return ConvertVocabularyLevel(vocabulary, &code, 0, dest);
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
