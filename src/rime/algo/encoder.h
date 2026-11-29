//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2013-07-17 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_ENCODER_H_
#define RIME_ENCODER_H_

#include <string_view>

#include <boost/regex.hpp>

#include <rime/common.h>
#include <rime_api.h>

namespace rime {

class RawCode : public vector<string> {
 public:
  RIME_DLL string ToString() const;
  RIME_DLL void FromString(const string& code_str);
  // Internal parsing path; not part of the exported API. The view is consumed
  // immediately and is not retained.
  void FromStringView(std::string_view code_str);
};

// Splits a space-separated code into syllables without copying them.
class SyllableIterator {
 public:
  explicit SyllableIterator(std::string_view code) : code_(code) {
    pos_ = code_.find_first_not_of(' ');
  }
  // Stores the next syllable and returns true; returns false at the end.
  bool Next(std::string_view* syllable) {
    if (pos_ == std::string_view::npos)
      return false;
    size_t end = code_.find(' ', pos_);
    if (end == std::string_view::npos)
      end = code_.size();
    *syllable = code_.substr(pos_, end - pos_);
    pos_ = code_.find_first_not_of(' ', end);
    return true;
  }

 private:
  std::string_view code_;
  size_t pos_ = std::string_view::npos;
};

// Returns true if `code` consists of exactly one non-empty space-separated
// token, storing it in `*syllable` when non-null. Returns false otherwise and
// leaves `*syllable` unchanged.
bool GetSingleSyllable(std::string_view code, std::string_view* syllable);

inline bool IsSingleSyllableCode(std::string_view code) {
  return GetSingleSyllable(code, nullptr);
}

class PhraseCollector {
 public:
  PhraseCollector() = default;
  virtual ~PhraseCollector() = default;

  // The views are only valid during the call; the collector must copy what it
  // keeps.
  virtual void CreateEntry(std::string_view phrase,
                           std::string_view code_str,
                           std::string_view value) = 0;
  // return a list of alternative code for the given word
  virtual bool TranslateWord(std::string_view word, vector<string>* code) = 0;
};

class Config;

class Encoder {
 public:
  Encoder(PhraseCollector* collector) : collector_(collector) {}
  virtual ~Encoder() = default;

  virtual bool LoadSettings(Config* /*config*/) { return false; }

  virtual bool EncodePhrase(const string& phrase, const string& value) = 0;

  void set_collector(PhraseCollector* collector) { collector_ = collector; }

 protected:
  PhraseCollector* collector_;
};

// Aa : code at index 0 for character at index 0
// Az : code at index -1 for character at index 0
// Za : code at index 0 for character at index -1
struct CodeCoords {
  int char_index;
  int code_index;
};

struct TableEncodingRule {
  int min_word_length;
  int max_word_length;
  vector<CodeCoords> coords;
};

// for rule-based phrase encoding
class RIME_DLL TableEncoder : public Encoder {
 public:
  TableEncoder(PhraseCollector* collector = nullptr);

  bool LoadSettings(Config* config) override;

  bool Encode(const RawCode& code, string* result);
  bool EncodePhrase(const string& phrase, const string& value) override;

  bool IsCodeExcluded(const string& code);

  bool loaded() const { return loaded_; }
  const vector<TableEncodingRule>& encoding_rules() const {
    return encoding_rules_;
  }
  const string& tail_anchor() const { return tail_anchor_; }

 protected:
  bool ParseFormula(const string& formula, TableEncodingRule* rule);
  int CalculateCodeIndex(const string& code, int index, int start);
  bool DfsEncode(const string& phrase,
                 const string& value,
                 size_t start_pos,
                 int depth,
                 int* limit);

  bool loaded_;
  // settings
  vector<TableEncodingRule> encoding_rules_;
  vector<boost::regex> exclude_patterns_;
  string tail_anchor_;
  // for optimization
  int max_phrase_length_;
  // Candidates found at each depth, reused across calls.
  vector<vector<string>> translations_;
  // The code being built, reused across calls.
  RawCode code_;
};

// for syllable-based phrase encoding
class ScriptEncoder : public Encoder {
 public:
  ScriptEncoder(PhraseCollector* collector);

  bool EncodePhrase(const string& phrase, const string& value) override;

 private:
  bool DfsEncode(std::string_view phrase,
                 std::string_view value,
                 size_t start_pos,
                 int depth,
                 int* limit);

  // Reused across calls: `code_` holds the space-joined code of the current
  // path, and `translations_[d]` holds the candidates found at depth d.
  string code_;
  vector<vector<string>> translations_;
};

}  // namespace rime

#endif  // RIME_ENCODER_H_
