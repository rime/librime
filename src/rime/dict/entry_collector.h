//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-11-27 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_ENTRY_COLLECTOR_H_
#define RIME_ENTRY_COLLECTOR_H_

#include <deque>
#include <queue>
#include <string_view>
#if defined(_MSC_VER)
#include <boost/container/deque.hpp>
#include <boost/container/options.hpp>
#endif
#include <boost/unordered/unordered_flat_map.hpp>

#include <rime/common.h>
#include <rime/algo/encoder.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/vocabulary.h>

namespace rime {

// The code is stored as the original space-separated string; parsing it into
// RawCode on demand is cheaper than keeping a vector<string> per entry.
struct RawDictEntry {
  string text;
  string code;
  double weight = 0.0;
};

// For the sake of memory usage, don't use word -> { code -> weight } as there
// may be many words, but may not be many alternative encodings for a word.
// The first encoding is stored inline to avoid one heap allocation per word;
// alternative encodings are rare.
struct WordEntries {
  bool has_encoding = false;
  string code;
  double weight = 0.0;
  vector<pair<string, double>> alternative_encodings;
};

// Word lookups pass string_view keys from the encoder, so the map accepts
// heterogeneous keys.
using WordMap =
    boost::unordered_flat_map<string, WordEntries, StringHash, std::equal_to<>>;
// [ (word, weight), ... ]
using EncodeQueue = std::queue<pair<string, string>>;

#if defined(_MSC_VER)
// MSVC's std::deque uses small blocks, which wastes memory for large
// collections of entries. Use larger blocks there while keeping the standard
// container elsewhere.
template <typename T>
using EntryBuffer = boost::container::deque<
    T,
    void,
    boost::container::deque_options_t<boost::container::block_bytes<4096>>>;
#else
template <typename T>
using EntryBuffer = std::deque<T>;
#endif

class PresetVocabulary;
class DictSettings;

class EntryCollector : public PhraseCollector {
 public:
  Syllabary syllabary;
  bool build_syllabary = true;
  // Entries are consumed from the front during table construction. A deque
  // releases completed blocks, unlike a vector with a moving cursor.
  EntryBuffer<RawDictEntry> entries;
  size_t num_entries = 0;
  // Upper bound of text bytes in entries, used to reserve reverse lookup data.
  size_t total_text_bytes = 0;
  ReverseLookupTable stems;

  EntryCollector();
  explicit EntryCollector(Syllabary&& fixed_syllabary);
  ~EntryCollector() override;

  void Configure(DictSettings* settings);
  // Collect all tables in one batch; temporary encoding data is released after.
  void Collect(const vector<path>& dict_files);

  // export contents of table and prism to text files
  void Dump(const path& file_path) const;

  void CreateEntry(std::string_view word,
                   std::string_view code_str,
                   std::string_view weight_str) override;
  bool TranslateWord(std::string_view word, vector<string>* code) override;

 protected:
  void LoadPresetVocabulary(DictSettings* settings);
  // call Collect() multiple times for all required tables
  void Collect(const path& dict_file);
  // encode all collected entries
  void Finish();

  the<PresetVocabulary> preset_vocabulary;
  the<Encoder> encoder;
  EncodeQueue encode_queue;
  set<string /* word */> collection;
  WordMap words;

 private:
  void CreateEntryImpl(std::string_view word,
                       std::string_view code_str,
                       std::string_view weight_str);
  // Drop duplicate single-syllable (word, code) pairs, keeping the first
  // occurrence and the original entry order.
  void DeduplicateEntries();
  // Add an encoding to a word; returns false when it is already recorded.
  bool AddWordEncoding(WordEntries* word, const string& code, double weight);
  // Build the word -> encodings map only when an encoder actually needs it.
  void EnsureWords();
  void BuildWords();

  string current_dict_file;
  size_t line_number;
  bool deduplicated_ = false;
  bool words_built_ = false;
};

}  // namespace rime

#endif  // RIME_ENTRY_COLLECTOR_H_
