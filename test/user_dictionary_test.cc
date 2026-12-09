//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <atomic>
#include <thread>
#include <type_traits>
#include <gtest/gtest.h>
#include <rime/common.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/dict_compiler.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/level_db.h>
#include <rime/dict/prism.h>
#include <rime/dict/table.h>
#include <rime/dict/text_db.h>
#include <rime/dict/user_db.h>
#include <rime/dict/user_dictionary.h>

using namespace rime;

namespace {

an<Dictionary> sys_dict;

void BuildSysDict() {
  if (sys_dict)
    return;
  sys_dict = std::make_shared<Dictionary>(
      "dictionary_test", vector<string>{},
      vector<of<Table>>{New<Table>(path{"dictionary_test.table.bin"})},
      New<Prism>(path{"dictionary_test.prism.bin"}));
  sys_dict->Remove();
  DictCompiler dc(sys_dict.get());
  ASSERT_TRUE(dc.Compile(path()));
  ASSERT_TRUE(sys_dict->Load());
}

struct CachedLevelDbBackend {
  using DbType = UserDbWrapper<CachedLevelDb>;
  static path file() { return path{"user_dict_test.userdb"}; }
};

struct TextDbBackend {
  using DbType = UserDbWrapper<TextDb>;
  static path file() { return path{"user_dict_test.userdb.txt"}; }
};

template <class Backend>
class UserDictionaryTest : public ::testing::Test {
 protected:
  using DbType = typename Backend::DbType;

  static void SetUpTestSuite() { BuildSysDict(); }

  void SetUp() override {
    db = New<DbType>(Backend::file(), "user_dict_test");
    if (db->Exists())
      db->Remove();
    ASSERT_TRUE(db->Open());
    ASSERT_TRUE(db->MetaUpdate("/tick", "100"));
    ud = NewUserDict();
  }

  void TearDown() override {
    ud.reset();
    db->Close();
    if (db->Exists())
      db->Remove();
  }

  the<UserDictionary> NewUserDict() {
    auto dict = std::make_unique<UserDictionary>("user_dict_test", db);
    dict->Attach(sys_dict->primary_table(), sys_dict->prism());
    EXPECT_TRUE(dict->Load());
    return dict;
  }

  // Writes a record directly to the db. The user db key format is
  // code + " \t" + text.
  void AddEntry(const string& code, const string& text, int commits = 1) {
    UserDbValue v;
    v.commits = commits;
    v.dee = 0.5;
    v.tick = 50;
    ASSERT_TRUE(db->Update(code + " \t" + text, v.Pack()));
  }

  // An entry as the translators pass it: custom_code is a user db code with
  // its trailing space.
  static DictEntry Phrase(const string& code, const string& text) {
    DictEntry entry;
    entry.text = text;
    entry.custom_code = code + " ";
    return entry;
  }

  an<DictEntry> FindWord(const string& input,
                         const string& text,
                         bool predictive = false,
                         UserDictionary* dict = nullptr) {
    UserDictEntryIterator iter;
    (dict ? dict : ud.get())->LookupWords(&iter, input, predictive, 0, nullptr);
    for (; !iter.exhausted(); iter.Next()) {
      auto e = iter.Peek();
      if (e && e->text == text)
        return e;
    }
    return nullptr;
  }

  an<DictEntry> FindInGraph(const string& input,
                            const string& text,
                            size_t predict_word_from_depth = 0,
                            UserDictionary* dict = nullptr) {
    SyllableGraph graph;
    Syllabifier syllabifier;
    if (syllabifier.BuildSyllableGraph(input, *sys_dict->prism(), &graph) <= 0)
      return nullptr;
    auto result = (dict ? dict : ud.get())
                      ->Lookup(graph, 0, 0, predict_word_from_depth, 0);
    if (!result)
      return nullptr;
    for (auto& group : *result) {
      for (auto& iter = group.second; !iter.exhausted(); iter.Next()) {
        auto e = iter.Peek();
        if (e && e->text == text)
          return e;
      }
    }
    return nullptr;
  }

  an<DbType> db;
  the<UserDictionary> ud;
};

using Backends = ::testing::Types<CachedLevelDbBackend, TextDbBackend>;
TYPED_TEST_SUITE(UserDictionaryTest, Backends);

}  // namespace

TYPED_TEST(UserDictionaryTest, ExactMatchFields) {
  this->AddEntry("ni", "你");
  auto e = this->FindWord("ni", "你");
  ASSERT_NE(nullptr, e);
  EXPECT_EQ(1, e->commit_count);
  EXPECT_EQ("ni ", e->custom_code);
}

TYPED_TEST(UserDictionaryTest, ExactMatchMultipleEntries) {
  this->AddEntry("da", "大");
  this->AddEntry("da", "打");
  EXPECT_NE(nullptr, this->FindWord("da", "大"));
  EXPECT_NE(nullptr, this->FindWord("da", "打"));
}

TYPED_TEST(UserDictionaryTest, MultipleCodeSyllables) {
  this->AddEntry("ni hao", "你好");
  EXPECT_NE(nullptr, this->FindWord("ni hao", "你好"));
  // a code matching up to a syllable boundary counts as an exact match
  auto e = this->FindWord("ni", "你好");
  ASSERT_NE(nullptr, e);
  EXPECT_EQ("~ hao", e->comment);
  EXPECT_EQ(nullptr, this->FindWord("nih", "你好"));
  EXPECT_NE(nullptr, this->FindWord("ni h", "你好", true));
}

TYPED_TEST(UserDictionaryTest, GraphLookup) {
  this->AddEntry("ni", "你");
  this->AddEntry("ni hao", "你好");
  EXPECT_NE(nullptr, this->FindInGraph("ni", "你"));
  EXPECT_NE(nullptr, this->FindInGraph("nihao", "你好"));
  EXPECT_EQ(nullptr, this->FindInGraph("ni", "你好"));
}

TYPED_TEST(UserDictionaryTest, PredictiveGraphLookup) {
  this->AddEntry("ni", "你");
  this->AddEntry("ni hao", "你好");
  auto e = this->FindInGraph("ni", "你好", 1);
  ASSERT_NE(nullptr, e);
  EXPECT_GT(e->matching_code_size, 0u);
}

TYPED_TEST(UserDictionaryTest, WritesAreVisibleToLaterLookups) {
  this->AddEntry("ni", "你");
  ASSERT_NE(nullptr, this->FindWord("ni", "你"));
  // written after the range was looked up (and cached)
  this->AddEntry("ni", "泥");
  this->AddEntry("ni hao", "你好");
  EXPECT_NE(nullptr, this->FindWord("ni", "泥"));
  EXPECT_NE(nullptr, this->FindInGraph("nihao", "你好"));
}

TYPED_TEST(UserDictionaryTest, UpdateEntry) {
  this->AddEntry("ni", "你", 1);
  ASSERT_NE(nullptr, this->FindWord("ni", "你"));
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni", "你"), 1));
  auto e = this->FindWord("ni", "你");
  ASSERT_NE(nullptr, e);
  EXPECT_EQ(2, e->commit_count);
}

TYPED_TEST(UserDictionaryTest, AddNewEntryViaUpdateEntry) {
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni", "泥"), 1));
  auto e = this->FindWord("ni", "泥");
  ASSERT_NE(nullptr, e);
  EXPECT_EQ(1, e->commit_count);
}

TYPED_TEST(UserDictionaryTest, BatchAddThenLookup) {
  for (int i = 0; i < 50; ++i)
    ASSERT_TRUE(this->ud->UpdateEntry(
        this->Phrase("ni", "test" + std::to_string(i)), 1));
  UserDictEntryIterator iter;
  EXPECT_EQ(50u, this->ud->LookupWords(&iter, "ni", true, 0, nullptr));
}

TYPED_TEST(UserDictionaryTest, DeleteThenRecommitRevivesEntry) {
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni hao", "你好"), 1));
  ASSERT_NE(nullptr, this->FindWord("ni hao", "你好"));
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni hao", "你好"), -1));
  EXPECT_EQ(nullptr, this->FindWord("ni hao", "你好"));
  EXPECT_EQ(nullptr, this->FindInGraph("nihao", "你好"));
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni hao", "你好"), 1));
  auto e = this->FindWord("ni hao", "你好");
  ASSERT_NE(nullptr, e);
  EXPECT_GE(e->commit_count, 1);
}

TYPED_TEST(UserDictionaryTest, InstancesSharingADbSeeEachOthersWrites) {
  auto other = this->NewUserDict();
  // other caches the range first
  EXPECT_EQ(nullptr, this->FindWord("ni hao", "你好", false, other.get()));
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni hao", "你好"), 1));
  EXPECT_NE(nullptr, this->FindWord("ni hao", "你好", false, other.get()));
  ASSERT_TRUE(other->UpdateEntry(this->Phrase("ni hao", "你好"), -1));
  EXPECT_EQ(nullptr, this->FindWord("ni hao", "你好"));
}

// A custom code may come without the trailing space user db codes end with,
// as from Lua scripts; it names the same entry.
TYPED_TEST(UserDictionaryTest, CustomCodeWithoutTrailingSpace) {
  DictEntry entry;
  entry.text = "泥";
  entry.custom_code = "ni";
  ASSERT_TRUE(this->ud->UpdateEntry(entry, 1));
  auto found = this->FindWord("ni", "泥");
  ASSERT_NE(nullptr, found);
  EXPECT_EQ(1, found->commit_count);
  ASSERT_TRUE(this->ud->UpdateEntry(this->Phrase("ni", "泥"), 1));
  found = this->FindWord("ni", "泥");
  ASSERT_NE(nullptr, found);
  EXPECT_EQ(2, found->commit_count);
}

TYPED_TEST(UserDictionaryTest, ResumeKeyMarksTheEndOfMatches) {
  this->AddEntry("ni", "你");
  this->AddEntry("ni hao", "你好");
  this->AddEntry("nin", "您");
  UserDictEntryIterator iter;
  string resume_key;
  // exact matches (up to a syllable boundary) only; stops at the first code
  // that continues the input, and resumes after the last match
  EXPECT_EQ(2u, this->ud->LookupWords(&iter, "ni", false, 0, &resume_key));
  EXPECT_EQ("ni hao \t你好", resume_key);
  // no match at all
  EXPECT_EQ(0u, this->ud->LookupWords(&iter, "zz", false, 0, &resume_key));
  EXPECT_EQ("\xff", resume_key);
  // predictive: exact matches don't count towards the limit
  resume_key.clear();
  EXPECT_EQ(3u, this->ud->LookupWords(&iter, "ni", true, 1, &resume_key));
  EXPECT_EQ("nin \t您", resume_key);
  EXPECT_EQ(0u, this->ud->LookupWords(&iter, "ni", true, 1, &resume_key));
  // the key past the input prefix is reported, so that translators can tell
  // no longer codes starting with the input exist. TextDb accessors don't
  // report it.
  this->AddEntry("pa", "怕");
  resume_key.clear();
  EXPECT_EQ(1u, this->ud->LookupWords(&iter, "nin", false, 0, &resume_key));
  if constexpr (std::is_same_v<TypeParam, CachedLevelDbBackend>) {
    EXPECT_EQ("pa \t怕", resume_key);
  }
}

// While a recovery task works on a disabled db in another thread, the user
// dictionary must neither read nor write it.
TYPED_TEST(UserDictionaryTest, DisabledDbIsNotTouched) {
  this->AddEntry("ni", "你");
  ASSERT_NE(nullptr, this->FindWord("ni", "你"));
  size_t loads = 0;
  if constexpr (std::is_same_v<TypeParam, CachedLevelDbBackend>)
    loads = this->db->chunk_loads();

  this->db->disable();
  EXPECT_FALSE(this->ud->loaded());
  EXPECT_TRUE(this->ud->readonly());
  UserDictEntryIterator iter;
  string resume_key;
  EXPECT_EQ(0u, this->ud->LookupWords(&iter, "pa", true, 0, &resume_key));
  EXPECT_EQ("\xff", resume_key);
  EXPECT_EQ(nullptr, this->FindInGraph("ni", "你"));
  EXPECT_FALSE(this->ud->NewTransaction());
  EXPECT_FALSE(this->ud->UpdateEntry(this->Phrase("ni", "泥"), 1));
  EXPECT_FALSE(this->ud->UpdateTickCount(1));
  if constexpr (std::is_same_v<TypeParam, CachedLevelDbBackend>) {
    EXPECT_EQ(loads, this->db->chunk_loads());
  }
  // the recovery task writes, then enables the db
  this->AddEntry("pa", "怕");
  this->db->enable();
  EXPECT_FALSE(this->ud->readonly());
  EXPECT_NE(nullptr, this->FindWord("pa", "怕"));
  EXPECT_EQ(nullptr, this->FindWord("ni", "泥"));
  EXPECT_TRUE(this->ud->UpdateEntry(this->Phrase("ni", "泥"), 1));
  EXPECT_NE(nullptr, this->FindWord("ni", "泥"));
}

// A recovery task restoring a snapshot in another thread, while the engine
// keeps looking up and committing.
template <class DbType>
void RunRecoveryWhileTyping(const string& name) {
  BuildSysDict();
  auto db = New<DbType>(path{name + ".userdb"}, name);
  if (db->Exists())
    db->Remove();
  ASSERT_TRUE(db->Open());
  ASSERT_TRUE(db->MetaUpdate("/tick", "100"));
  UserDictionary ud(name, db);
  ud.Attach(sys_dict->primary_table(), sys_dict->prism());
  ASSERT_TRUE(ud.Load());

  db->disable();  // as UserDbRecoveryTask does before it is scheduled
  std::atomic<bool> done{false};
  std::thread recovery([&] {
    UserDbValue v;
    v.commits = 1;
    v.dee = 0.5;
    v.tick = 50;
    for (int i = 0; i < 3000; ++i)
      db->Update("ni \trestored" + std::to_string(i), v.Pack());
    done = true;
  });
  DictEntry phrase;
  phrase.text = "你";
  phrase.custom_code = "ni ";
  size_t lookups_while_disabled = 0;
  while (!done) {
    UserDictEntryIterator iter;
    lookups_while_disabled += ud.LookupWords(&iter, "ni", true, 0, nullptr);
    if (!ud.readonly() && ud.NewTransaction()) {
      ud.UpdateEntry(phrase, 1);
      ud.RevertRecentTransaction();
    }
  }
  recovery.join();
  db->enable();
  // nothing was read or written while recovering, and the restore is intact
  EXPECT_EQ(0u, lookups_while_disabled);
  UserDictEntryIterator iter;
  EXPECT_EQ(3000u, ud.LookupWords(&iter, "ni", true, 0, nullptr));
  db->Close();
  db->Remove();
}

TEST(UserDictionaryRecoveryTest, EngineStaysOffCacheDbDuringRecovery) {
  RunRecoveryWhileTyping<UserDbWrapper<CachedLevelDb>>("recovery_cached_test");
}

TEST(UserDictionaryRecoveryTest, EngineStaysOffLevelDbDuringRecovery) {
  RunRecoveryWhileTyping<UserDbWrapper<LevelDb>>("recovery_leveldb_test");
}

namespace {

// A LevelDb whose range reads fail after a few records, as on a disk error.
class FailingScansDb : public LevelDb {
 public:
  using LevelDb::LevelDb;
  an<DbAccessor> Query(const string& key) override {
    auto accessor = LevelDb::Query(key);
    return fail_scans && accessor ? New<Accessor>(accessor) : accessor;
  }
  bool fail_scans = false;

 private:
  class Accessor : public DbAccessor {
   public:
    explicit Accessor(an<DbAccessor> base) : base_(std::move(base)) {}
    bool Reset() override { return base_->Reset(); }
    bool Jump(const string& key) override { return base_->Jump(key); }
    bool GetNextRecord(string* key, string* value) override {
      return read_++ < 2 && base_->GetNextRecord(key, value);
    }
    bool exhausted() override { return read_ >= 2 || base_->exhausted(); }
    bool failed() override { return read_ > 2; }

   private:
    an<DbAccessor> base_;
    size_t read_ = 0;
  };
};

}  // namespace

// Learning builds on the stored count, though reading its range fails.
TEST(UserDictionaryReadErrorTest, LearningKeepsTheCount) {
  auto db = New<CacheDb<FailingScansDb>>(path{"user_dict_error_test.userdb"},
                                          "user_dict_error_test");
  if (db->Exists())
    db->Remove();
  ASSERT_TRUE(db->Open());
  ASSERT_TRUE(db->MetaUpdate("/tick", "100"));
  // more records than fit one chunk around the phrase, so that its range is
  // still cold when learning
  for (int i = 0; i < 300; ++i) {
    ASSERT_TRUE(db->Update("na " + std::to_string(i) + " \tx", "c=1 d=1 t=1"));
    ASSERT_TRUE(db->Update("nu " + std::to_string(i) + " \tx", "c=1 d=1 t=1"));
  }
  ASSERT_TRUE(db->Update("ni hao \t你好", "c=7 d=1 t=90"));
  ASSERT_TRUE(db->Close());
  ASSERT_TRUE(db->Open());
  db->fail_scans = true;
  {
    UserDictionary ud("user_dict_error_test", db);
    ASSERT_TRUE(ud.Load());
    DictEntry phrase;
    phrase.text = "你好";
    phrase.custom_code = "ni hao ";
    ASSERT_TRUE(ud.UpdateEntry(phrase, 1));
  }
  db->fail_scans = false;
  ASSERT_TRUE(db->Close());
  ASSERT_TRUE(db->Open());
  string value;
  ASSERT_TRUE(db->Fetch("ni hao \t你好", &value));
  UserDbValue v(value);
  EXPECT_EQ(8, v.commits);
  db->Close();
  db->Remove();
}
