//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#include <gtest/gtest.h>

#include <memory>
#include <string_view>

#include <rime/common.h>
#include <rime/algo/encoder.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/dict_compiler.h>

class RimeDictionaryTest : public ::testing::Test {
 public:
  void SetUp() override {
    if (!dict_) {
      dict_ = std::make_unique<rime::Dictionary>(
          "dictionary_test", std::vector<std::string>{},
          std::vector<rime::of<rime::Table>>{
              rime::New<rime::Table>(rime::path{"dictionary_test.table.bin"})},
          rime::New<rime::Prism>(rime::path{"dictionary_test.prism.bin"}));
    }
    if (!rebuilt_) {
      dict_->Remove();
      rime::DictCompiler dict_compiler(dict_.get());
      dict_compiler.Compile(rime::path());  // no schema file
      rebuilt_ = true;
    }
    dict_->Load();
  }
  void TearDown() override { dict_.reset(); }

 protected:
  static rime::the<rime::Dictionary> dict_;
  static bool rebuilt_;
};

rime::the<rime::Dictionary> RimeDictionaryTest::dict_;
bool RimeDictionaryTest::rebuilt_ = false;

TEST_F(RimeDictionaryTest, Ready) {
  EXPECT_TRUE(dict_->loaded());
}

TEST_F(RimeDictionaryTest, SimpleLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator it;
  dict_->LookupWords(&it, "zhong", false);
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe4\xb8\xad", it.Peek()->text);  // 中
  ASSERT_EQ(1, it.Peek()->code.size());
  rime::RawCode raw_code;
  ASSERT_TRUE(dict_->Decode(it.Peek()->code, &raw_code));
  EXPECT_EQ("zhong", raw_code.ToString());
}

TEST_F(RimeDictionaryTest, PredictiveLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator it;
  dict_->LookupWords(&it, "z", true);
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe5\x92\x8b", it.Peek()->text);  // 咋
  ASSERT_EQ(1, it.Peek()->code.size());
  rime::RawCode raw_code;
  ASSERT_TRUE(dict_->Decode(it.Peek()->code, &raw_code));
  EXPECT_EQ("za", raw_code.ToString());
}

TEST_F(RimeDictionaryTest, LookupWordsAcceptsStringView) {
  ASSERT_TRUE(dict_->loaded());
  // A view into a larger buffer is looked up like a standalone string.
  const rime::string buffer = "xxzhongyy";
  std::string_view code(buffer.data() + 2, 5);
  rime::DictEntryIterator it;
  EXPECT_EQ(1u, dict_->LookupWords(&it, code, false));
  ASSERT_FALSE(it.exhausted());
  EXPECT_EQ("\xe4\xb8\xad", it.Peek()->text);  // 中
}

TEST_F(RimeDictionaryTest, PredictiveLookupFromInputPrefixView) {
  ASSERT_TRUE(dict_->loaded());
  // The sentence translator hands the dictionary views of the current input,
  // so predictive lookups must work on prefixes that are not NUL-terminated.
  const rime::string input = "zheshiyigebijiaochangdeshurufa";
  std::string_view active_input(input);
  rime::DictEntryIterator it;
  EXPECT_GT(dict_->LookupWords(&it, active_input.substr(0, 1), true), 0u);
  ASSERT_FALSE(it.exhausted());
  EXPECT_FALSE(it.Peek()->text.empty());
}

TEST_F(RimeDictionaryTest, LookupWordsIgnoresEmptyCode) {
  // Darts reads a zero length as "NUL-terminated", so an empty view must be
  // rejected before it reaches the trie.
  const rime::string code = "zhong";
  // A zero-length view that still points at "zhong": Darts would resolve it.
  const std::string_view empty_prefix = std::string_view(code).substr(0, 0);
  ASSERT_EQ(code.data(), empty_prefix.data());
  rime::DictEntryIterator prefix;
  EXPECT_EQ(0u, dict_->LookupWords(&prefix, empty_prefix, false));
  EXPECT_TRUE(prefix.exhausted());

  // A default-constructed view has no data pointer at all.
  rime::DictEntryIterator it;
  EXPECT_EQ(0u, dict_->LookupWords(&it, std::string_view(), false));
  EXPECT_TRUE(it.exhausted());
}

TEST_F(RimeDictionaryTest, ScriptLookup) {
  ASSERT_TRUE(dict_->loaded());
  rime::SyllableGraph g;
  rime::Syllabifier s;
  rime::string input("shurufa");
  ASSERT_TRUE(s.BuildSyllableGraph(input, *dict_->prism(), &g) > 0);
  EXPECT_EQ(g.interpreted_length, g.input_length);
  auto c = dict_->Lookup(g, 0);
  ASSERT_TRUE(bool(c));

  ASSERT_TRUE(c->find(3) != c->end());
  rime::DictEntryIterator& d3((*c)[3]);
  EXPECT_FALSE(d3.exhausted());
  auto e1 = d3.Peek();
  ASSERT_TRUE(bool(e1));
  EXPECT_EQ(1, e1->code.size());
  EXPECT_EQ(3, e1->text.length());
  EXPECT_TRUE(d3.Next());

  ASSERT_TRUE(c->find(5) != c->end());
  rime::DictEntryIterator& d5((*c)[5]);
  EXPECT_FALSE(d5.exhausted());
  auto e2 = d5.Peek();
  ASSERT_TRUE(bool(e2));
  EXPECT_EQ(2, e2->code.size());

  ASSERT_TRUE(c->find(7) != c->end());
  rime::DictEntryIterator& d7((*c)[7]);
  EXPECT_FALSE(d7.exhausted());
  auto e3 = d7.Peek();
  ASSERT_TRUE(bool(e3));
  EXPECT_EQ(3, e3->code.size());
  EXPECT_EQ(9, e3->text.length());
  EXPECT_FALSE(d7.Next());
}

TEST_F(RimeDictionaryTest, ScriptLookupWithExclude) {
  ASSERT_TRUE(dict_->loaded());
  rime::SyllableGraph g;
  rime::Syllabifier s;
  rime::string input("gei");
  rime::hash_set<rime::string> blacklist{"\xe7\xbb\x99"};  // 给
  ASSERT_TRUE(s.BuildSyllableGraph(input, *dict_->prism(), &g) > 0);
  EXPECT_EQ(g.interpreted_length, g.input_length);
  auto c = dict_->Lookup(g, 0, &blacklist);
  EXPECT_TRUE(!c);
}

// Entries of a predictive lookup come out best first: shorter remaining code,
// then higher weight. Every entry is visited exactly once.
static void ExpectBestFirst(rime::Dictionary* dict,
                            const rime::string& code,
                            size_t min_entries) {
  rime::DictEntryIterator it;
  dict->LookupWords(&it, code, true);
  const size_t total = it.entry_count();
  ASSERT_GE(total, min_entries);
  size_t n = 0;
  rime::an<rime::DictEntry> prev;
  rime::set<std::pair<rime::string, rime::string>> seen;
  while (!it.exhausted()) {
    auto e = it.Peek();
    ASSERT_TRUE(bool(e));
    rime::RawCode raw_code;
    ASSERT_TRUE(dict->Decode(e->code, &raw_code));
    EXPECT_TRUE(seen.emplace(e->text, raw_code.ToString()).second)
        << "duplicate entry " << e->text;
    // the first entry is taken from the first matching key, unsorted.
    if (n > 1) {
      if (prev->remaining_code_length == e->remaining_code_length) {
        EXPECT_GE(prev->weight, e->weight) << prev->text << " " << e->text;
      } else {
        EXPECT_LT(prev->remaining_code_length, e->remaining_code_length);
      }
    }
    prev = e;
    ++n;
    it.Next();
  }
  EXPECT_EQ(total, n);
}

TEST_F(RimeDictionaryTest, PredictiveLookupOrder) {
  ASSERT_TRUE(dict_->loaded());
  ExpectBestFirst(dict_.get(), "z", 50);
  // an empty code matches every entry in the dictionary
  ExpectBestFirst(dict_.get(), "", 1000);
}

// Iterating a copy must not consume or reorder the original.
TEST_F(RimeDictionaryTest, CopiedIteratorsAreIndependent) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator it;
  dict_->LookupWords(&it, "z", true);
  ASSERT_FALSE(it.exhausted());
  auto drain = [](rime::DictEntryIterator& iter) {
    rime::vector<rime::string> texts;
    while (!iter.exhausted()) {
      texts.push_back(iter.Peek()->text);
      iter.Next();
    }
    return texts;
  };
  rime::DictEntryIterator copy(it);
  rime::DictEntryIterator assigned;
  assigned = it;
  auto from_copy = drain(copy);
  auto from_assigned = drain(assigned);
  auto from_original = drain(it);
  EXPECT_EQ(it.entry_count(), from_original.size());
  EXPECT_EQ(from_original, from_copy);
  EXPECT_EQ(from_original, from_assigned);
}

TEST_F(RimeDictionaryTest, SkipDropsCachedEntry) {
  ASSERT_TRUE(dict_->loaded());
  rime::DictEntryIterator peeked;
  rime::DictEntryIterator fresh;
  dict_->LookupWords(&peeked, "z", true);
  dict_->LookupWords(&fresh, "z", true);
  ASSERT_TRUE(bool(peeked.Peek()));
  ASSERT_TRUE(peeked.Skip(3));
  ASSERT_TRUE(fresh.Skip(3));
  auto a = peeked.Peek();
  auto b = fresh.Peek();
  ASSERT_TRUE(a && b);
  EXPECT_EQ(b->text, a->text);
  // compare spellings; rime::Code::operator== is not exported from rime.dll
  rime::RawCode code_a;
  rime::RawCode code_b;
  ASSERT_TRUE(dict_->Decode(a->code, &code_a));
  ASSERT_TRUE(dict_->Decode(b->code, &code_b));
  EXPECT_EQ(code_b.ToString(), code_a.ToString());
}

TEST_F(RimeDictionaryTest, TableLookupWithExclude) {
  ASSERT_TRUE(dict_->loaded());
  rime::string input("gei");
  rime::hash_set<rime::string> blacklist{"\xe7\xbb\x99"};  // 给
  rime::DictEntryIterator iter;
  size_t keys = dict_->LookupWords(&iter, input, true, 100, &blacklist);
  EXPECT_EQ(keys, 1);
  EXPECT_TRUE(iter.exhausted());
}

TEST(CompactDictionaryTest, CompilesAndQueriesAllSingleSyllables) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "compact_dictionary_test", {},
      {rime::New<rime::Table>(rime::path{"compact_dictionary_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"compact_dictionary_test.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path()));
  ASSERT_TRUE(dict->Load());

  rime::DictEntryIterator entries;
  ASSERT_EQ(1u, dict->LookupWords(&entries, "a", false));
  ASSERT_EQ(2u, entries.entry_count());
  ASSERT_FALSE(entries.exhausted());
  EXPECT_EQ("one", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("two", entries.Peek()->text);
  EXPECT_FALSE(entries.Next());

  ASSERT_EQ(1u, dict->LookupWords(&entries, "b", false));
  ASSERT_FALSE(entries.exhausted());
  EXPECT_EQ("three", entries.Peek()->text);

  dict->Remove();
}

TEST(CompactDictionaryTest, CompilesAllSingleSyllablePack) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "compact_dictionary_test", {"compact_dictionary_pack_test"},
      {rime::New<rime::Table>(
           rime::path{"compact_dictionary_test_pack.table.bin"}),
       rime::New<rime::Table>(
           rime::path{"compact_dictionary_pack_test.table.bin"})},
      rime::New<rime::Prism>(
          rime::path{"compact_dictionary_test_pack.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path()));
  ASSERT_TRUE(dict->Load());

  rime::DictEntryIterator entries;
  ASSERT_EQ(1u, dict->LookupWords(&entries, "a", false));
  ASSERT_EQ(3u, entries.entry_count());
  EXPECT_FALSE(entries.exhausted());
  EXPECT_EQ("one", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("two", entries.Peek()->text);
  ASSERT_TRUE(entries.Next());
  EXPECT_EQ("four", entries.Peek()->text);
  EXPECT_FALSE(entries.Next());

  dict->Remove();
}

// The speller algebra in data/test/ambiguous_code_test.schema.yaml collapses
// seven distinct codes into the single Prism key "code", so an exact lookup
// builds one chunk per original code and the best entry sits in the fourth
// chunk. Peek() has to return it before any Next() builds the heap.
// Regression for rime/librime#1294.
TEST(AmbiguousCodeTest, SortsBeforeFirstPeek) {
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "ambiguous_code_test", {},
      {rime::New<rime::Table>(rime::path{"ambiguous_code_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"ambiguous_code_test.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path{"ambiguous_code_test.schema.yaml"}));
  ASSERT_TRUE(dict->Load());

  // chunks are added in syllabary order, that is by the code as the first
  // transform leaves it: w2, w4, w6, w9 then w8, w7, w5, w3
  auto collect = [&](const rime::hash_set<rime::string>* blacklist,
                     rime::vector<rime::string>* texts) {
    rime::DictEntryIterator it;
    EXPECT_EQ(1u, dict->LookupWords(&it, "code", false, 0, blacklist));
    ASSERT_FALSE(it.exhausted());
    EXPECT_EQ(8u, it.entry_count());
    rime::set<rime::string> seen;
    double prev_weight = 0.0;
    while (!it.exhausted()) {
      auto e = it.Peek();
      ASSERT_TRUE(bool(e));
      EXPECT_TRUE(seen.insert(e->text).second) << "duplicate entry " << e->text;
      if (!texts->empty()) {
        EXPECT_GT(prev_weight, e->weight)
            << texts->back() << " then " << e->text;
      }
      prev_weight = e->weight;
      texts->push_back(e->text);
      it.Next();
    }
  };

  rime::DictEntryIterator probe;
  EXPECT_EQ(1u, dict->LookupWords(&probe, "code", false));
  ASSERT_FALSE(probe.exhausted());
  auto first = probe.Peek();
  ASSERT_TRUE(bool(first));
  EXPECT_EQ("w9", first->text);

  const rime::vector<rime::string> expected{"w9", "w8", "w7", "w6",
                                            "w5", "w4", "w3", "w2"};
  rime::vector<rime::string> all;
  collect(nullptr, &all);
  EXPECT_EQ(expected, all);

  // the runner-up shares a chunk with the entry that is filtered out
  rime::hash_set<rime::string> excludes_best{"w9"};
  rime::vector<rime::string> without_best;
  collect(&excludes_best, &without_best);
  EXPECT_EQ(rime::vector<rime::string>(expected.begin() + 1, expected.end()),
            without_best);

  // the filtered entry heads the first chunk, so AddFilter() has to move on
  // through the already sorted result
  rime::hash_set<rime::string> excludes_first_chunk{"w2"};
  rime::vector<rime::string> without_first_chunk;
  collect(&excludes_first_chunk, &without_first_chunk);
  EXPECT_EQ(rime::vector<rime::string>(expected.begin(), expected.end() - 1),
            without_first_chunk);

  dict->Remove();
}
