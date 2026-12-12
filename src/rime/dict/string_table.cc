//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2014-07-04 GONG Chen <chen.sst@gmail.com>
//

#include <cstdint>
#include <istream>
#include <sstream>
#include <streambuf>

#include <marisa/iostream.h>

#include <rime/common.h>
#include <rime/dict/string_table.h>

namespace {

class ImageStreamBuf : public std::streambuf {
 public:
  ImageStreamBuf(const char* ptr, size_t size) {
    char* begin = const_cast<char*>(ptr);
    setg(begin, begin, begin + size);
  }
};

// A marisa::Agent allocates its traversal state on first use; set_query resets
// that state before every query, so one agent can be reused per thread.
marisa::Agent& LocalAgent() {
  thread_local marisa::Agent agent;
  return agent;
}

}  // namespace

namespace rime {

StringTable::StringTable(const char* ptr, size_t size) {
  if (IsAligned(ptr)) {
    trie_.map(ptr, size);
  } else {
    // Older files may place the MARISA image at an unaligned byte offset.
    // Deserialize into MARISA-owned aligned storage to avoid UB / SIGBUS.
    ImageStreamBuf buffer(ptr, size);
    std::istream stream(&buffer);
    marisa::read(stream, &trie_);
  }
}

bool StringTable::HasKey(const string& key) {
  marisa::Agent& agent = LocalAgent();
  agent.set_query(key.c_str());
  return trie_.lookup(agent);
}

StringId StringTable::Lookup(const string& key) {
  marisa::Agent& agent = LocalAgent();
  agent.set_query(key.c_str());
  if (trie_.lookup(agent)) {
    return agent.key().id();
  } else {
    return kInvalidStringId;
  }
}

void StringTable::CommonPrefixMatch(const string& query,
                                    vector<StringId>* result) {
  marisa::Agent& agent = LocalAgent();
  agent.set_query(query.c_str());
  result->clear();
  while (trie_.common_prefix_search(agent)) {
    result->push_back(agent.key().id());
  }
}

void StringTable::Predict(const string& query, vector<StringId>* result) {
  marisa::Agent& agent = LocalAgent();
  agent.set_query(query.c_str());
  result->clear();
  while (trie_.predictive_search(agent)) {
    result->push_back(agent.key().id());
  }
}

string StringTable::GetString(StringId string_id) {
  marisa::Agent& agent = LocalAgent();
  agent.set_query(string_id);
  try {
    trie_.reverse_lookup(agent);
  } catch (const marisa::Exception& /*ex*/) {
    LOG(ERROR) << "invalid id for string table: " << string_id;
    return string();
  }
  return string(agent.key().ptr(), agent.key().length());
}

size_t StringTable::NumKeys() const {
  return trie_.size();
}

size_t StringTable::BinarySize() const {
  return trie_.io_size();
}

void StringTableBuilder::Add(const string& key,
                             double weight,
                             StringId* reference) {
  AddView(std::string_view(key), weight, reference);
}

void StringTableBuilder::AddView(std::string_view key,
                                 double weight,
                                 StringId* reference) {
  keys_.push_back(key.empty() ? "" : key.data(), key.size(), (float)weight);
  references_.push_back(reference);
}

void StringTableBuilder::Clear() {
  trie_.clear();
  keys_.clear();
  references_.clear();
}

void StringTableBuilder::Build() {
  trie_.build(keys_);
  UpdateReferences();
}

void StringTableBuilder::UpdateReferences() {
  if (keys_.size() != references_.size()) {
    return;
  }
  marisa::Agent agent;
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (references_[i]) {
      *references_[i] = keys_[i].id();
    }
  }
}

void StringTableBuilder::Dump(char* ptr, size_t size) {
  if (size < BinarySize()) {
    LOG(ERROR) << "insufficient memory to dump string table.";
    return;
  }

  std::stringstream stream;
  stream << trie_;
  stream.read(ptr, size);
}

}  // namespace rime
