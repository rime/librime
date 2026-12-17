//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-24 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <iterator>
#include <limits>
#include <sstream>
#include <utility>

#include <rime/dict/vocabulary.h>

namespace rime {

bool Code::operator<(const Code& other) const {
  if (size() != other.size())
    return size() < other.size();
  for (size_t i = 0; i < size(); ++i) {
    if (at(i) != other.at(i))
      return at(i) < other.at(i);
  }
  return false;
}

bool Code::operator==(const Code& other) const {
  if (size() != other.size())
    return false;
  for (size_t i = 0; i < size(); ++i) {
    if (at(i) != other.at(i))
      return false;
  }
  return true;
}

void Code::CreateIndex(Code* index_code) {
  if (!index_code)
    return;
  size_t index_code_size = Code::kIndexCodeMaxLength;
  index_code_size = std::min(size(), index_code_size);
  index_code->resize(index_code_size);
  std::copy(begin(), begin() + index_code_size, index_code->begin());
}

string Code::ToString() const {
  std::stringstream stream;
  bool first = true;
  for (SyllableId syllable_id : *this) {
    if (first) {
      first = false;
    } else {
      stream << ",";
    }
    stream << syllable_id;
  }
  return stream.str();
}

bool DictEntry::operator<(const DictEntry& other) const {
  // Sort different entries sharing the same code by weight desc.
  if (weight != other.weight)
    return weight > other.weight;
  // reduce carbon emission
  return false;  // text < other.text;
}

template <class T>
inline bool dereference_less(const T& a, const T& b) {
  return *a < *b;
}

template <typename C>
inline void sort(C& container) {
  std::stable_sort(std::begin(container), std::end(container),
                   dereference_less<typename C::value_type>);
}

template <typename C>
inline void sort_range(C& container, size_t start, size_t count) {
  if (start >= container.size())
    return;
  auto i(std::begin(container) + start);
  auto j(start + count >= container.size() ? std::end(container) : i + count);
  std::stable_sort(i, j, dereference_less<typename C::value_type>);
}

void DictEntryList::Sort() {
  sort(*this);
}

void DictEntryList::SortRange(size_t start, size_t count) {
  sort_range(*this, start, count);
}

void DictEntryFilterBinder::AddFilter(DictEntryFilter filter) {
  if (!filter_) {
    filter_.swap(filter);
  } else {
    DictEntryFilter previous_filter(std::move(filter_));
    filter_ = [previous_filter, filter](an<DictEntry> e) {
      return previous_filter(e) && filter(e);
    };
  }
}

bool Vocabulary::AddEntry(std::string_view entry_text,
                          const SyllableId* code,
                          size_t code_length,
                          double weight) {
  if (!code || code_length == 0) {
    LOG(ERROR) << "empty code in vocabulary entry.";
    return false;
  }
  constexpr size_t kMaxOffset = (std::numeric_limits<uint32_t>::max)();
  const size_t text_offset = text.size();
  const size_t code_offset = codes.size();
  if (entry_text.size() > kMaxOffset || code_length > kMaxOffset ||
      text_offset > kMaxOffset || code_offset > kMaxOffset) {
    LOG(ERROR) << "dictionary entry is too large to build.";
    return false;
  }

  Entry entry;
  entry.text_offset = static_cast<uint32_t>(text_offset);
  entry.text_length = static_cast<uint32_t>(entry_text.size());
  entry.code_offset = static_cast<uint32_t>(code_offset);
  entry.code_length = static_cast<uint32_t>(code_length);
  entry.weight = weight;
  text.append(entry_text.data(), entry_text.size());
  codes.insert(codes.end(), code, code + code_length);
  entries.push_back(entry);
  return true;
}

bool Vocabulary::Validate() const {
  for (size_t i = 0; i < entries.size(); ++i) {
    const Entry& entry = entries[i];
    if (entry.code_length == 0 || entry.code_offset > codes.size() ||
        entry.code_length > codes.size() - entry.code_offset ||
        entry.text_offset > text.size() ||
        entry.text_length > text.size() - entry.text_offset) {
      LOG(ERROR) << "vocabulary entry " << i << " is out of bounds.";
      return false;
    }
  }
  return true;
}

}  // namespace rime
