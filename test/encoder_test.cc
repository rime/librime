//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2012-07-21 GONG Chen <chen.sst@gmail.com>
//
#include <gtest/gtest.h>
#include <map>
#include <string_view>
#include <tuple>

#include <rime/common.h>
#include <rime/config.h>
#include <rime/algo/encoder.h>

TEST(RimeEncoderTest, Settings) {
  rime::Config config;
  config["encoder"]["rules"][0]["length_equal"] = 2;
  config["encoder"]["rules"][0]["formula"] = "AaAzBaBz";
  config["encoder"]["rules"][1]["length_equal"] = 3;
  config["encoder"]["rules"][1]["formula"] = "AaBaCaBz";
  config["encoder"]["rules"][2]["length_in_range"][0] = 4;
  config["encoder"]["rules"][2]["length_in_range"][1] = 9;
  config["encoder"]["rules"][2]["formula"] = "AaBaCaZz";
  rime::TableEncoder encoder;
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.loaded());
  const auto& rules(encoder.encoding_rules());
  ASSERT_EQ(3, rules.size());
  EXPECT_EQ(2, rules[0].min_word_length);
  EXPECT_EQ(2, rules[0].max_word_length);
  EXPECT_EQ(4, rules[2].min_word_length);
  EXPECT_EQ(9, rules[2].max_word_length);
  ASSERT_EQ(4, rules[0].coords.size());
  EXPECT_EQ(0, rules[0].coords[0].char_index);
  EXPECT_EQ(0, rules[0].coords[0].code_index);
  EXPECT_EQ(0, rules[0].coords[1].char_index);
  EXPECT_EQ(-1, rules[0].coords[1].code_index);
  EXPECT_EQ(1, rules[0].coords[2].char_index);
  EXPECT_EQ(0, rules[0].coords[2].code_index);
  EXPECT_EQ(1, rules[0].coords[3].char_index);
  EXPECT_EQ(-1, rules[0].coords[3].code_index);
  ASSERT_EQ(4, rules[2].coords.size());
  EXPECT_EQ(0, rules[2].coords[0].char_index);
  EXPECT_EQ(0, rules[2].coords[0].code_index);
  EXPECT_EQ(1, rules[2].coords[1].char_index);
  EXPECT_EQ(0, rules[2].coords[1].code_index);
  EXPECT_EQ(2, rules[2].coords[2].char_index);
  EXPECT_EQ(0, rules[2].coords[2].code_index);
  EXPECT_EQ(-1, rules[2].coords[3].char_index);
  EXPECT_EQ(-1, rules[2].coords[3].code_index);
}

TEST(RimeEncoderTest, ExcludePatterns) {
  rime::Config config;
  config["encoder"]["exclude_patterns"][0] = "^x.*$";
  rime::TableEncoder encoder;
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.IsCodeExcluded("x"));
  EXPECT_TRUE(encoder.IsCodeExcluded("xyz"));
  EXPECT_FALSE(encoder.IsCodeExcluded("XYZ"));
}

TEST(RimeEncoderTest, Encode) {
  rime::TableEncoder encoder;
  rime::Config config;
  rime::RawCode c0;
  rime::RawCode c1;
  c0.FromString("abc def");
  c1.FromString("abc def ghi");
  rime::string result;
  // case 1
  config["encoder"]["rules"][0]["length_equal"] = 2;
  config["encoder"]["rules"][0]["formula"] = "AaAbBaBb";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c0, &result));
  EXPECT_EQ("abde", result);
  // case 2
  config["encoder"]["rules"][1]["length_in_range"][0] = 3;
  config["encoder"]["rules"][1]["length_in_range"][1] = 5;
  config["encoder"]["rules"][1]["formula"] = "AaAzBaBzCaCz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c1, &result));
  EXPECT_EQ("acdfgi", result);
  // case 3
  config["encoder"]["rules"][0]["formula"] = "AaAzBaBzCaCz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c0, &result));
  EXPECT_EQ("acdf", result);
  // case 4
  config["encoder"]["rules"][0]["formula"] = "AaAbZyZz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c0, &result));
  EXPECT_EQ("abef", result);
  // case 5
  config["encoder"]["rules"][0]["formula"] = "AaAaBbBbZzZz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c0, &result));
  EXPECT_EQ("aaeeff", result);
  // case 6
  config["encoder"]["rules"][1]["formula"] = "AzAzByByZaZa";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c1, &result));
  EXPECT_EQ("cceegg", result);
  // case 7
  config["encoder"]["rules"][0]["formula"] = "AaBaYaZaZz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c0, &result));
  EXPECT_EQ("adf", result);
}

TEST(RimeEncoderTest, TailAnchor) {
  rime::TableEncoder encoder;
  rime::Config config;
  config["encoder"]["rules"][0]["length_equal"] = 3;
  config["encoder"]["tail_anchor"] = "'";
  rime::RawCode c;
  c.FromString("zyx'wvu'tsr qpo'nmlk'jih gfedcba");
  rime::string result;
  // case 1
  config["encoder"]["rules"][0]["formula"] = "AaAzBaBzCaCz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c, &result));
  EXPECT_EQ("zxqoga", result);
  // case 2
  config["encoder"]["rules"][0]["formula"] = "AaAbAcAzBwBxByBz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c, &result));
  EXPECT_EQ("zyxuqpo", result);
  // case 3
  config["encoder"]["rules"][0]["formula"] = "AaAbAcAdAzBaBxByBz";
  encoder.LoadSettings(&config);
  EXPECT_TRUE(encoder.Encode(c, &result));
  EXPECT_EQ("zyxwuqpo", result);
}

TEST(RimeEncoderTest, CalculateCodeIndex) {
  class ExposedTableEncoder : public rime::TableEncoder {
   public:
    using rime::TableEncoder::CalculateCodeIndex;
  };
  rime::Config config;
  config["encoder"]["tail_anchor"] = "|";
  ExposedTableEncoder encoder;
  encoder.LoadSettings(&config);

  const rime::string code = "ab|cd|ef|g";
  // Negative indices count back from the first tail anchor after `start`.
  EXPECT_EQ(1, encoder.CalculateCodeIndex(code, -1, 1));
  EXPECT_EQ(4, encoder.CalculateCodeIndex(code, -1, 4));
  EXPECT_EQ(3, encoder.CalculateCodeIndex(code, -2, 4));
  EXPECT_EQ(1, encoder.CalculateCodeIndex(code, -3, 4));
  EXPECT_EQ(2, encoder.CalculateCodeIndex("abc", -1, 0));
  // Non-negative indices count forward, skipping tail anchors.
  EXPECT_EQ(0, encoder.CalculateCodeIndex(code, 0, 0));
  EXPECT_EQ(1, encoder.CalculateCodeIndex(code, 1, 0));
  EXPECT_EQ(3, encoder.CalculateCodeIndex(code, 2, 0));
  EXPECT_EQ(4, encoder.CalculateCodeIndex(code, 3, 0));
}

// ScriptEncoder is internal to the library, so these tests only build when it
// is linked statically. Match the other tests that exercise private APIs.
#if !defined(_WIN32) || !defined(RIME_IMPORTS)

namespace {

// Records encoded entries and serves a fixed word -> codes table.
class RecordingCollector : public rime::PhraseCollector {
 public:
  void CreateEntry(std::string_view phrase,
                   std::string_view code_str,
                   std::string_view value) override {
    entries.emplace_back(std::string(phrase), std::string(code_str),
                         std::string(value));
  }

  bool TranslateWord(std::string_view word,
                     rime::vector<rime::string>* code) override {
    auto it = codes.find(word);
    if (it == codes.end())
      return false;
    *code = it->second;
    return true;
  }

  std::map<rime::string, rime::vector<rime::string>, std::less<>> codes;
  // (phrase, code, value) in the order they are created.
  std::vector<std::tuple<rime::string, rime::string, rime::string>> entries;
};

}  // namespace

TEST(RimeEncoderTest, ScriptEncoderJoinsSyllablesAndTriesLongestFirst) {
  RecordingCollector collector;
  collector.codes["a"] = {"a", "A"};
  collector.codes["b"] = {"b"};
  collector.codes["c"] = {"c"};
  collector.codes["ab"] = {"ab"};
  collector.codes["bc"] = {"bc"};
  rime::ScriptEncoder encoder(&collector);

  // Every full segmentation is emitted: the longest match first at each
  // position, the first translation first, and syllables joined with spaces.
  const std::vector<std::tuple<rime::string, rime::string, rime::string>>
      expected = {
          {"abc", "ab c", "1"}, {"abc", "a bc", "1"},  {"abc", "a b c", "1"},
          {"abc", "A bc", "1"}, {"abc", "A b c", "1"},
  };
  ASSERT_TRUE(encoder.EncodePhrase("abc", "1"));
  EXPECT_EQ(expected, collector.entries);

  // A second phrase reuses the encoder's scratch buffers without leaking state.
  collector.entries.clear();
  ASSERT_TRUE(encoder.EncodePhrase("abc", "1"));
  EXPECT_EQ(expected, collector.entries);
}

TEST(RimeEncoderTest, ScriptEncoderFailsWithoutFullSegmentation) {
  RecordingCollector collector;
  collector.codes["a"] = {"a"};
  collector.codes["b"] = {"b"};
  rime::ScriptEncoder encoder(&collector);

  EXPECT_FALSE(encoder.EncodePhrase("ac", "1"));
  EXPECT_TRUE(collector.entries.empty());

  ASSERT_TRUE(encoder.EncodePhrase("ab", "1"));
  ASSERT_EQ(1, collector.entries.size());
  EXPECT_EQ(std::make_tuple("ab", "a b", "1"), collector.entries[0]);
}

#endif  // !defined(_WIN32) || !defined(RIME_IMPORTS)
