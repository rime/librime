//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Reverse lookup must honor schema-declared syllable delimiters
// (`speller/delimiter`). Regression: ReverseLookupTranslator hardcoded an
// empty delimiter set, so input like "xi'an" could not be syllabified and
// the lookup listed no candidates at all.
//
#include <gtest/gtest.h>
#include <rime_api.h>
#include <rime/dict/dict_compiler.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/prism.h>
#include <rime/dict/reverse_lookup_dictionary.h>
#include <rime/dict/table.h>
#include <rime/gear/reverse_lookup_weight.h>
#include <fstream>
#include <string>

namespace {

constexpr const char* kSchemaYaml = R"YAML(# encoding: utf-8
schema:
  schema_id: reverse_lookup_delimiter_test
  name: reverse lookup delimiter test
engine:
  processors: [recognizer, speller]
  segmentors: [matcher, abc_segmentor]
  translators: [reverse_lookup_translator]
speller:
  alphabet: "abcdefghijklmnopqrstuvwxyz'"
  delimiter: " '"
recognizer:
  patterns:
    reverse_lookup: "^`[a-z']*$"
reverse_lookup:
  dictionary: dictionary_test
  prefix: "`"
)YAML";

// Types |keys| in a fresh session and returns the menu texts joined by '|'.
std::string Candidates(const char* keys) {
  RimeApi* api = rime_get_api();
  RimeSessionId session = api->create_session();
  EXPECT_NE(0, session);
  EXPECT_TRUE(api->select_schema(session, "reverse_lookup_delimiter_test"));
  for (const char* p = keys; *p; ++p) {
    api->process_key(session, static_cast<unsigned char>(*p), 0);
  }
  std::string result;
  RIME_STRUCT(RimeContext, ctx);
  if (api->get_context(session, &ctx)) {
    for (int i = 0; i < ctx.menu.num_candidates; ++i) {
      if (i) {
        result += '|';
      }
      result += ctx.menu.candidates[i].text ? ctx.menu.candidates[i].text : "";
    }
    api->free_context(&ctx);
  }
  api->destroy_session(session);
  return result;
}

}  // namespace

#if !defined(_WIN32) || !defined(RIME_IMPORTS)
TEST(ReverseLookupDictionary, BuildsAndReloadsEntriesAndStems) {
  auto db = rime::New<rime::ReverseDb>(rime::path{"reverse_builder_test.bin"});
  db->Remove();
  rime::Syllabary syllabary{"a", "b", "c"};
  rime::Vocabulary vocabulary;
  rime::ShortDictEntry entry;
  entry.text = "shared";
  vocabulary[0].entries.push_back(entry);
  vocabulary[1].entries.push_back(entry);
  rime::ShortDictEntry other;
  other.text = "other";
  vocabulary[1].entries.push_back(other);
  rime::ReverseLookupTable stems;
  stems["shared"].insert("z");
  stems["shared"].insert("a");
  stems["stem-only"].insert("b");

  ASSERT_TRUE(db->Build(nullptr, syllabary, vocabulary, stems, 123));
  ASSERT_TRUE(db->Save());
  ASSERT_TRUE(db->Load());
  EXPECT_EQ(123u, db->dict_file_checksum());
  rime::ReverseLookupDictionary dictionary(db);
  rime::string result;
  ASSERT_TRUE(dictionary.ReverseLookup("shared", &result));
  EXPECT_EQ("a b", result);
  ASSERT_TRUE(dictionary.ReverseLookup("other", &result));
  EXPECT_EQ("b", result);
  ASSERT_TRUE(dictionary.LookupStems("shared", &result));
  EXPECT_EQ("a z", result);
  ASSERT_TRUE(dictionary.LookupStems("stem-only", &result));
  EXPECT_EQ("b", result);
  EXPECT_FALSE(dictionary.ReverseLookup("stem-only", &result));
  EXPECT_FALSE(dictionary.LookupStems("other", &result));
  db->Remove();
}

TEST(ReverseLookupDictionary, OrdersExistingReadingsByTableWeight) {
  // Only build a small in-memory fixture for the test. Production sorting
  // reads existing .table.bin and .reverse.bin without rebuilding either.
  auto table = rime::New<rime::Table>(
      rime::path{"reverse_lookup_weight_test.table.bin"});
  table->Remove();
  rime::Syllabary syllables{"ji", "qi", "xi"};
  rime::Vocabulary vocabulary;
  rime::Code ji_code;
  ji_code.push_back(0);
  rime::Code qi_code;
  qi_code.push_back(1);
  vocabulary[0].entries.emplace_back("骑", ji_code, 1.0);
  // An unrelated homophone with a larger weight must not affect "骑".
  vocabulary[1].entries.emplace_back("其", qi_code, 200.0);
  vocabulary[1].entries.emplace_back("骑", qi_code, 100.0);
  ASSERT_TRUE(table->Build(syllables, vocabulary, 3));
  ASSERT_TRUE(table->Save());
  ASSERT_TRUE(table->Load());

  auto dictionary = rime::New<rime::Dictionary>(
      "reverse_lookup_weight_test", rime::vector<rime::string>{},
      rime::vector<rime::of<rime::Table>>{table}, rime::an<rime::Prism>{});

  rime::string codes = "ji qi";
  rime::SortReverseLookupCodesByWeight("骑", &codes, dictionary.get());
  EXPECT_EQ("qi ji", codes);

  codes = "ji xi qi";
  rime::SortReverseLookupCodesByWeight("骑", &codes, dictionary.get());
  EXPECT_EQ("qi ji xi", codes);  // unknown reading stays last

  codes = "ji qi";
  rime::SortReverseLookupCodesByWeight("不存在", &codes, dictionary.get());
  EXPECT_EQ("ji qi", codes);  // no weight found: unchanged

  table->Close();
  table->Remove();
}

TEST(ReverseLookupDictionary, BuildsCompactEntriesAndStems) {
  auto db = rime::New<rime::ReverseDb>(
      rime::path{"reverse_compact_builder_test.bin"});
  db->Remove();
  rime::Syllabary syllabary{"a", "b"};
  rime::CompactDictEntryList entries;
  entries.text = "sharedother";
  entries.entries = {{0, 6, 0, 1.0}, {0, 6, 1, 2.0}, {6, 5, 1, 3.0}};
  rime::ReverseLookupTable stems;
  stems["shared"].insert("z");

  ASSERT_TRUE(db->Build(nullptr, syllabary, entries, stems, 456));
  ASSERT_TRUE(db->Save());
  ASSERT_TRUE(db->Load());
  rime::ReverseLookupDictionary dictionary(db);
  rime::string result;
  ASSERT_TRUE(dictionary.ReverseLookup("shared", &result));
  EXPECT_EQ("a b", result);
  ASSERT_TRUE(dictionary.ReverseLookup("other", &result));
  EXPECT_EQ("b", result);
  ASSERT_TRUE(dictionary.LookupStems("shared", &result));
  EXPECT_EQ("z", result);
  db->Remove();
}
#endif

TEST(ReverseLookupTranslator, HonorsSchemaDelimiter) {
  // Compile the shared pinyin fixture (dictionary_test.dict.yaml contains
  // "西安 xi an") into the working directory, which the test environment
  // uses as the deployed resource root.
  rime::the<rime::Dictionary> dict(new rime::Dictionary(
      "dictionary_test", {},
      {rime::New<rime::Table>(rime::path{"dictionary_test.table.bin"})},
      rime::New<rime::Prism>(rime::path{"dictionary_test.prism.bin"})));
  dict->Remove();
  rime::DictCompiler compiler(dict.get());
  ASSERT_TRUE(compiler.Compile(rime::path()));
  ASSERT_TRUE(dict->Load());

  std::ofstream("reverse_lookup_delimiter_test.schema.yaml") << kSchemaYaml;

  EXPECT_NE(std::string::npos, Candidates("`xian").find("西安"));
  // Before the fix a delimiter in the input terminated the lookup.
  EXPECT_NE(std::string::npos, Candidates("`xi'an").find("西安"));
}

TEST(ReverseLookup, SortsCommentsWithoutTargetPrism) {
  std::ofstream("reverse_weight_source.dict.yaml")
      << "---\nname: reverse_weight_source\nversion: '1'\n...\n"
      << "骑\ta\t100\n";
  std::ofstream("reverse_weight_target.dict.yaml")
      << "---\nname: reverse_weight_target\nversion: '1'\n...\n"
      << "骑\tji\t1\n骑\tqi\t100\n";
  for (const rime::string name :
       {"reverse_weight_source", "reverse_weight_target"}) {
    rime::Dictionary dict(
        name, {}, {rime::New<rime::Table>(rime::path{name + ".table.bin"})},
        rime::New<rime::Prism>(rime::path{name + ".prism.bin"}));
    dict.Remove();
    rime::DictCompiler compiler(&dict);
    ASSERT_TRUE(compiler.Compile(rime::path{}));
  }
  ASSERT_TRUE(std::filesystem::remove("reverse_weight_target.prism.bin"));
  std::ofstream("reverse_weight_test.schema.yaml") << R"yaml(schema:
  schema_id: reverse_weight_test
  name: Reverse lookup weights
engine:
  processors: [recognizer, speller]
  segmentors: [matcher, abc_segmentor]
  translators: [table_translator, reverse_lookup_translator]
  filters: [reverse_lookup_filter@weights]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
recognizer:
  patterns:
    reverse_lookup: '^`[a-z]*$'
translator:
  dictionary: reverse_weight_source
  enable_user_dict: false
  enable_sentence: false
reverse_lookup:
  dictionary: reverse_weight_source
  prefix: "`"
  target: weights
weights:
  dictionary: reverse_weight_target
  tags: [abc]
  overwrite_comment: true
)yaml";

  auto* api = rime_get_api();
  for (const char* input : {"a", "`a"}) {
    SCOPED_TRACE(input);
    const auto session = api->create_session();
    ASSERT_NE(0, session);
    EXPECT_TRUE(api->select_schema(session, "reverse_weight_test"));
    for (const char* key = input; *key; ++key) {
      api->process_key(session, static_cast<unsigned char>(*key), 0);
    }
    RIME_STRUCT(RimeContext, ctx);
    if (api->get_context(session, &ctx)) {
      EXPECT_GT(ctx.menu.num_candidates, 0);
      if (ctx.menu.num_candidates > 0) {
        EXPECT_STREQ("骑", ctx.menu.candidates[0].text);
        EXPECT_STREQ("qi ji", ctx.menu.candidates[0].comment);
      }
      api->free_context(&ctx);
    } else {
      ADD_FAILURE() << "Could not retrieve composition context";
    }
    api->destroy_session(session);
  }
  for (const rime::string name :
       {"reverse_weight_source", "reverse_weight_target"}) {
    for (const char* suffix :
         {".dict.yaml", ".table.bin", ".reverse.bin", ".prism.bin"}) {
      std::filesystem::remove(name + suffix);
    }
  }
  std::filesystem::remove("reverse_weight_test.schema.yaml");
}
