//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-17 Zou xu <zouivex@gmail.com>
//
#include <algorithm>
#include <memory>
#include <string_view>

#include <gtest/gtest.h>

#include <rime/algo/algebra.h>
#include <rime/dict/prism.h>

using namespace rime;

class RimePrismTest : public ::testing::Test {
 protected:
  RimePrismTest() {}

  void SetUp() override {
    prism_ = std::make_unique<Prism>(path{"prism_test.bin"});
    prism_->Remove();
    set<string> keyset;
    keyset.insert("google");   // 4
    keyset.insert("good");     // 2
    keyset.insert("goodbye");  // 3
    keyset.insert("microsoft");
    keyset.insert("macrosoft");
    keyset.insert("adobe");  // 0 == id
    keyset.insert("yahoo");
    keyset.insert("baidu");  // 1

    prism_->Build(keyset);
  }

  void TearDown() override {}

  the<Prism> prism_;
};

TEST_F(RimePrismTest, SaveAndLoad) {
  EXPECT_TRUE(prism_->Save());
  Prism test(prism_->file_path());
  EXPECT_TRUE(test.Load());

  EXPECT_EQ(prism_->array_size(), test.array_size());
}

TEST_F(RimePrismTest, Metadata) {
  EXPECT_EQ(prism_->max_key_length(), 9);  // "macrosoft"
}

TEST_F(RimePrismTest, HasKey) {
  EXPECT_TRUE(prism_->HasKey("google"));
  EXPECT_FALSE(prism_->HasKey("googlesoft"));

  EXPECT_TRUE(prism_->HasKey("microsoft"));
  EXPECT_FALSE(prism_->HasKey("peoplesoft"));
}

TEST_F(RimePrismTest, GetValue) {
  int value = -1;
  EXPECT_TRUE(prism_->GetValue("adobe", &value));
  EXPECT_EQ(value, 0);
  value = -1;
  EXPECT_TRUE(prism_->GetValue("baidu", &value));
  EXPECT_EQ(value, 1);
}

TEST_F(RimePrismTest, ScriptSpellingsOrderedBySyllableId) {
  prism_->Remove();
  Syllabary syllabary{"a", "b", "c"};
  Script script;
  script["2"] = {Spelling("c"), Spelling("a"), Spelling("b")};
  ASSERT_TRUE(prism_->Build(syllabary, &script, 0, 0));
  ASSERT_TRUE(prism_->Save());

  {
    Prism loaded{prism_->file_path()};
    ASSERT_TRUE(loaded.Load());
    int value = -1;
    ASSERT_TRUE(loaded.GetValue("2", &value));
    ASSERT_EQ(value, 0);
    auto* metadata = loaded.Find<prism::Metadata>(0);
    ASSERT_NE(metadata, nullptr);
    const auto* spelling_map = metadata->spelling_map.get();
    ASSERT_NE(spelling_map, nullptr);
    const auto& item = spelling_map->at[value];
    ASSERT_EQ(item.size, 3u);
    EXPECT_EQ(item.at[0].syllable_id, 0);
    EXPECT_EQ(item.at[1].syllable_id, 1);
    EXPECT_EQ(item.at[2].syllable_id, 2);
  }
  prism_->Remove();
}

TEST_F(RimePrismTest, CommonPrefixMatch) {
  vector<Prism::Match> result;

  prism_->CommonPrefixSearch("goodbye", &result);
  // result is good and goodbye.
  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].value, 2);   // good
  EXPECT_EQ(result[0].length, 4);  // good
  EXPECT_EQ(result[1].value, 3);   // goodbye
  EXPECT_EQ(result[1].length, 7);  // goodbye
}
TEST_F(RimePrismTest, ExpandSearch) {
  vector<Prism::Match> result;

  prism_->ExpandSearch("goo", &result, 10);
  // result is good, google and goodbye (ordered by length asc).
  ASSERT_EQ(result.size(), 3);
  EXPECT_EQ(result[0].value, 2);   // good
  EXPECT_EQ(result[0].length, 4);  // good
  EXPECT_EQ(result[1].value, 4);   // google
  EXPECT_EQ(result[1].length, 6);  // google
  EXPECT_EQ(result[2].value, 3);   // goodbye
  EXPECT_EQ(result[2].length, 7);  // goodbye
}
TEST_F(RimePrismTest, ExpandSearchLimit) {
  vector<Prism::Match> result;
  prism_->ExpandSearch("goo", &result, 2);
  // result is good and google.

  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
  EXPECT_EQ(result[1].value, 4);
  EXPECT_EQ(result[1].length, 6);
}

TEST_F(RimePrismTest, CommonPrefixSearchWithLength) {
  const string input("xxgoodbye");
  vector<Prism::Match> result;

  prism_->CommonPrefixSearch(std::string_view(input).substr(2, 4), &result);
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
}

TEST_F(RimePrismTest, ExpandSearchWithLength) {
  const string input("xxgoodbye");
  vector<Prism::Match> result;

  prism_->ExpandSearch(std::string_view(input).substr(2, 3), &result, 10);

  ASSERT_EQ(result.size(), 3);
  EXPECT_EQ(result[0].value, 2);
  EXPECT_EQ(result[0].length, 4);
  EXPECT_EQ(result[1].value, 4);
  EXPECT_EQ(result[1].length, 6);
  EXPECT_EQ(result[2].value, 3);
  EXPECT_EQ(result[2].length, 7);
}
