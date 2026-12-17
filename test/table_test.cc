//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-03 GONG Chen <chen.sst@gmail.com>
//
#include <gtest/gtest.h>

#include <initializer_list>
#include <memory>

#include <rime/algo/syllabifier.h>
#include <rime/dict/table.h>

namespace {

void AddEntry(rime::CompactVocabulary* voc,
              std::initializer_list<rime::SyllableId> code,
              const char* text,
              double weight = 1.0) {
  ASSERT_TRUE(
      rime::AppendCompactEntry(text, code.begin(), code.size(), weight, voc));
}

}  // namespace

class RimeTableTest : public ::testing::Test {
 public:
  void SetUp() override {
    if (!table_) {
      table_ = std::make_unique<rime::Table>(rime::path{"table_test.bin"});
      table_->Remove();
      rime::Syllabary syll;
      rime::CompactVocabulary voc;
      PrepareSampleVocabulary(syll, voc);
      ASSERT_TRUE(table_->Build(syll, voc, voc.entries.size()));
      ASSERT_TRUE(table_->Save());
    }
    table_->Load();
  }
  void TearDown() override { table_->Close(); }

 protected:
  static void PrepareSampleVocabulary(rime::Syllabary& syll,
                                      rime::CompactVocabulary& voc);
  static rime::string Text(const rime::TableAccessor& a) {
    return table_->GetEntryText(*a.entry());
  }
  static rime::the<rime::Table> table_;
};

rime::the<rime::Table> RimeTableTest::table_;

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
class InspectableTable : public rime::Table {
 public:
  using Table::Table;
  bool has_builder() const { return bool(string_table_builder_); }
};
#endif

TEST(TableBuilder, RejectsMalformedCompactVocabulary) {
  rime::Syllabary syllabary{"0"};
  rime::Table table(rime::path{"table_malformed.bin"});
  table.Remove();

  auto make_vocabulary = [] {
    rime::CompactVocabulary compact;
    compact.text = "ab";
    compact.codes = {0};
    rime::CompactEntry entry;
    entry.text_length = 1;
    entry.code_length = 1;
    entry.weight = 1.0;
    compact.entries.push_back(entry);
    return compact;
  };

  auto compact = make_vocabulary();
  compact.entries[0].text_offset = 2;  // past the text blob
  EXPECT_FALSE(table.Build(syllabary, compact, 1));

  compact = make_vocabulary();
  compact.entries[0].code_offset = 1;  // past the code blob
  EXPECT_FALSE(table.Build(syllabary, compact, 1));

  compact = make_vocabulary();
  compact.entries[0].code_length = 0;  // empty code
  EXPECT_FALSE(table.Build(syllabary, compact, 1));

  table.Remove();
}

void RimeTableTest::PrepareSampleVocabulary(rime::Syllabary& syll,
                                            rime::CompactVocabulary& voc) {
  syll.insert("0");
  // no entries for '0', however
  syll.insert("1");
  syll.insert("2");
  syll.insert("3");
  syll.insert("4");
  // Table index order: sorted by the first three syllables, with exact-length
  // entries before longer tail entries.
  AddEntry(&voc, {1}, "yi");
  AddEntry(&voc, {1, 2, 3}, "yi-er-san");
  AddEntry(&voc, {1, 2, 3, 4}, "yi-er-san-si");
  AddEntry(&voc, {1, 2, 3, 2, 1}, "yi-er-san-er-yi");
  AddEntry(&voc, {2}, "er");
  AddEntry(&voc, {2}, "liang");
  AddEntry(&voc, {2}, "lia");
  AddEntry(&voc, {3}, "san");
  AddEntry(&voc, {3}, "sa");
}

TEST_F(RimeTableTest, IntegrityTest) {
  table_ = std::make_unique<rime::Table>(rime::path{"table_test.bin"});
  ASSERT_TRUE(bool(table_));
  ASSERT_TRUE(table_->Load());
}

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST_F(RimeTableTest, BuilderReleasedAfterSuccessfulRetry) {
  InspectableTable table(rime::path{"table_retry_test.bin"});
  table.Remove();
  rime::Syllabary syll;
  rime::CompactVocabulary voc;
  PrepareSampleVocabulary(syll, voc);

  // Trigger an index-build failure after BeginBuild() has created the builder.
  const rime::SyllableId saved_syllable = voc.codes[0];
  voc.codes[0] = static_cast<rime::SyllableId>(syll.size());
  EXPECT_FALSE(table.Build(syll, voc, voc.entries.size()));
  EXPECT_TRUE(table.has_builder());

  voc.codes[0] = saved_syllable;
  table.Remove();
  ASSERT_TRUE(table.Build(syll, voc, voc.entries.size()));
  ASSERT_TRUE(table.Save());
  EXPECT_FALSE(table.has_builder());
  ASSERT_TRUE(table.Load());
  auto result = table.QueryWords(2);
  ASSERT_EQ(3, result.remaining());
  EXPECT_EQ("er", table.GetEntryText(*result.entry()));
  ASSERT_TRUE(result.Next());
  EXPECT_EQ("liang", table.GetEntryText(*result.entry()));
  ASSERT_TRUE(result.Next());
  EXPECT_EQ("lia", table.GetEntryText(*result.entry()));
  table.Remove();
}
#endif

TEST_F(RimeTableTest, SimpleQuery) {
  EXPECT_STREQ("0", table_->GetSyllableById(0).c_str());
  EXPECT_STREQ("3", table_->GetSyllableById(3).c_str());
  EXPECT_STREQ("4", table_->GetSyllableById(4).c_str());

  rime::TableAccessor v = table_->QueryWords(1);
  ASSERT_FALSE(v.exhausted());
  ASSERT_EQ(1, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi", Text(v).c_str());
  EXPECT_EQ(1.0, v.entry()->weight);
  EXPECT_FALSE(v.Next());

  v = table_->QueryWords(2);
  ASSERT_EQ(3, v.remaining());
  EXPECT_STREQ("er", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("liang", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("lia", Text(v).c_str());

  v = table_->QueryWords(3);
  ASSERT_EQ(2, v.remaining());
  EXPECT_STREQ("san", Text(v).c_str());
  v.Next();
  EXPECT_STREQ("sa", Text(v).c_str());

  rime::Code code;
  code.push_back(1);
  code.push_back(2);
  code.push_back(3);
  v = table_->QueryPhrases(code);
  ASSERT_FALSE(v.exhausted());
  ASSERT_EQ(1, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() == nullptr);
  EXPECT_FALSE(v.Next());

  code.push_back(4);
  v = table_->QueryPhrases(code);
  EXPECT_FALSE(v.exhausted());
  EXPECT_EQ(2, v.remaining());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san-si", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() != nullptr);
  ASSERT_EQ(1, v.extra_code()->size);
  EXPECT_EQ(4, *v.extra_code()->at);
  EXPECT_TRUE(v.Next());
  ASSERT_TRUE(v.entry() != nullptr);
  EXPECT_STREQ("yi-er-san-er-yi", Text(v).c_str());
  ASSERT_TRUE(v.extra_code() != nullptr);
  ASSERT_EQ(2, v.extra_code()->size);
  EXPECT_EQ(2, v.extra_code()->at[0]);
  EXPECT_EQ(1, v.extra_code()->at[1]);
}

TEST_F(RimeTableTest, QueryWithSyllableGraph) {
  const rime::string input("yiersansi");
  rime::SyllableGraph g;
  g.input_length = input.length();
  g.interpreted_length = g.input_length;
  g.vertices[0] = rime::kNormalSpelling;
  g.vertices[2] = rime::kNormalSpelling;
  g.vertices[4] = rime::kNormalSpelling;
  g.vertices[7] = rime::kNormalSpelling;
  g.vertices[9] = rime::kNormalSpelling;
  g.edges[0][2][1].type = rime::kNormalSpelling;
  g.edges[0][2][1].end_pos = 2;
  g.edges[2][4][2].type = rime::kNormalSpelling;
  g.edges[2][4][2].end_pos = 4;
  g.edges[4][7][3].type = rime::kNormalSpelling;
  g.edges[4][7][3].end_pos = 7;
  g.edges[7][9][4].type = rime::kNormalSpelling;
  g.edges[7][9][4].end_pos = 9;
  g.indices[0][1].push_back(&g.edges[0][2][1]);
  g.indices[2][2].push_back(&g.edges[2][4][2]);
  g.indices[4][3].push_back(&g.edges[4][7][3]);
  g.indices[7][4].push_back(&g.edges[7][9][4]);

  rime::TableQueryResult result;
  ASSERT_TRUE(table_->Query(g, 0, &result));
  EXPECT_EQ(2, result.size());
  ASSERT_TRUE(result.find(2) != result.end());
  ASSERT_EQ(1, result[2].size());
  EXPECT_STREQ("yi", Text(result[2].front()).c_str());
  ASSERT_TRUE(result.find(7) != result.end());
  ASSERT_EQ(2, result[7].size());
  EXPECT_STREQ("yi-er-san", Text(result[7].front()).c_str());
  EXPECT_STREQ("yi-er-san-si", Text(result[7].back()).c_str());
  ASSERT_EQ(1, result[7].back().extra_code()->size);
  EXPECT_EQ(4, result[7].back().extra_code()->at[0]);
  ASSERT_TRUE(result.find(6) == result.end());
  ASSERT_TRUE(result.find(7) != result.end());

  ASSERT_TRUE(table_->Query(g, 2, &result));
  EXPECT_EQ(1, result.size());
  ASSERT_TRUE(result.find(4) != result.end());
  ASSERT_EQ(1, result[4].size());
  EXPECT_STREQ("er", Text(result[4].front()).c_str());
  EXPECT_TRUE(result[4].front().Next());
  EXPECT_STREQ("liang", Text(result[4].front()).c_str());
  EXPECT_TRUE(result[4].front().Next());
  EXPECT_STREQ("lia", Text(result[4].front()).c_str());
  EXPECT_FALSE(result[4].front().Next());
}
