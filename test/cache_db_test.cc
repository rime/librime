//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <chrono>
#include <fstream>
#include <map>
#include <optional>
#include <random>

#include <gtest/gtest.h>

#include <rime/dict/level_db.h>

using namespace rime;

namespace {

string MakeKey(int i) {
  // codes sort in the same order as i; some share prefixes
  char code[32];
  snprintf(code, sizeof(code), "c%04d x%d ", i / 3, i % 3);
  return string(code) + '\t' + "w" + std::to_string(i);
}

string MakeValue(int i) {
  return "c=" + std::to_string(i) + " d=0.5 t=" + std::to_string(i * 7);
}

using Records = vector<std::pair<string, string>>;

// Records from key `from` on, as seen through a db accessor.
Records ScanFrom(Db* db, const string& from, size_t max_count) {
  Records out;
  auto accessor = db->Query("");
  if (!accessor)
    return out;
  accessor->Jump(from);
  string key;
  string value;
  while (out.size() < max_count && accessor->GetNextRecord(&key, &value))
    out.emplace_back(key, value);
  return out;
}

// Everything a prefix query reports, including the key of the first record
// past the prefix, which callers use to resume.
struct QueryTrace {
  bool exhausted_at_start;
  Records records;
  string last_key;
  bool operator==(const QueryTrace& o) const {
    return exhausted_at_start == o.exhausted_at_start && records == o.records &&
           last_key == o.last_key;
  }
};

[[maybe_unused]] std::ostream& operator<<(std::ostream& os,
                                          const QueryTrace& t) {
  os << "exhausted=" << t.exhausted_at_start << " n=" << t.records.size();
  if (!t.records.empty())
    os << " first=" << t.records.front().first;
  return os << " last_key=" << t.last_key;
}

QueryTrace TraceQuery(Db* db, const string& prefix, const string& jump) {
  QueryTrace t{};
  auto accessor = db->Query(prefix);
  if (!accessor)
    return t;
  t.exhausted_at_start = accessor->exhausted();
  if (!jump.empty())
    accessor->Jump(jump);
  string key;
  string value;
  while (accessor->GetNextRecord(&key, &value))
    t.records.emplace_back(key, value);
  t.last_key = key;
  return t;
}

// Random numbers for randomized tests. Seeded by gtest; reproduce a failure
// with --gtest_random_seed=<the seed printed in the failure trace>.
class Rng {
 public:
  explicit Rng(unsigned salt)
      : seed_(::testing::UnitTest::GetInstance()->random_seed() + salt),
        engine_(seed_) {}
  // Returns a number in [lo, hi].
  int operator()(int lo, int hi) {
    return std::uniform_int_distribution<int>(lo, hi)(engine_);
  }
  unsigned seed() const { return seed_; }

 private:
  unsigned seed_;
  std::mt19937 engine_;
};

// A LevelDb whose accessors fail after reading fail_after records, and whose
// point reads fail while fail_fetches is set, as on disk errors.
class FlakyLevelDb : public LevelDb {
 public:
  using LevelDb::LevelDb;

  an<DbAccessor> Query(const string& key) override {
    ++queries;
    auto accessor = LevelDb::Query(key);
    return accessor ? New<Accessor>(accessor, this) : nullptr;
  }

  bool Fetch(const string& key, string* value) override {
    return !fail_fetches && LevelDb::Fetch(key, value);
  }

  size_t fail_after = SIZE_MAX;
  bool fail_fetches = false;
  size_t queries = 0;

 private:
  class Accessor : public DbAccessor {
   public:
    Accessor(an<DbAccessor> base, FlakyLevelDb* db)
        : base_(std::move(base)), db_(db) {}
    bool Reset() override { return base_->Reset(); }
    bool Jump(const string& key) override { return base_->Jump(key); }
    bool GetNextRecord(string* key, string* value) override {
      if (read_ >= db_->fail_after) {
        failed_ = true;
        return false;
      }
      ++read_;
      return base_->GetNextRecord(key, value);
    }
    bool exhausted() override { return failed_ || base_->exhausted(); }
    bool failed() override { return failed_; }

   private:
    an<DbAccessor> base_;
    FlakyLevelDb* db_;
    size_t read_ = 0;
    bool failed_ = false;
  };
};

class CacheDbTest : public ::testing::Test {
 protected:
  void SetUp() override { Reset("cache_db_test.userdb"); }
  void TearDown() override {
    db_.reset();
    ref_.reset();
  }

  void Reset(const string& name) {
    db_ = std::make_shared<CachedLevelDb>(path{name}, "cache_db_test");
    db_->Remove();
    ASSERT_TRUE(db_->Open());
    // a plain LevelDb holding the same data, as a reference
    ref_ = std::make_shared<LevelDb>(path{name + ".ref"}, "cache_db_test");
    ref_->Remove();
    ASSERT_TRUE(ref_->Open());
  }

  // Writes to both dbs.
  void Put(const string& key, const string& value) {
    ASSERT_TRUE(db_->Update(key, value));
    ASSERT_TRUE(ref_->Update(key, value));
  }
  void Del(const string& key) {
    ASSERT_TRUE(db_->Erase(key));
    ASSERT_TRUE(ref_->Erase(key));
  }

  void Populate(int n) {
    for (int i = 0; i < n; ++i)
      Put(MakeKey(i), MakeValue(i));
    ASSERT_TRUE(db_->MetaUpdate("/tick", "42"));
    ASSERT_TRUE(ref_->MetaUpdate("/tick", "42"));
    // reopen so that nothing is cached
    ASSERT_TRUE(db_->Close());
    ASSERT_TRUE(db_->Open());
  }

  void ExpectSameFrom(const string& from, size_t count = 1000000) {
    EXPECT_EQ(ScanFrom(ref_.get(), from, count),
              ScanFrom(db_.get(), from, count))
        << "scan from '" << from << "'";
  }

  void ExpectSameFetch(const string& key) {
    string a;
    string b;
    bool fa = db_->Fetch(key, &a);
    bool fb = ref_->Fetch(key, &b);
    EXPECT_EQ(fb, fa) << key;
    if (fa && fb) {
      EXPECT_EQ(b, a) << key;
    }
  }

  an<CachedLevelDb> db_;
  an<LevelDb> ref_;
};

}  // namespace

TEST_F(CacheDbTest, NothingLoadedOnOpen) {
  Populate(2000);
  EXPECT_EQ(0u, db_->chunk_count());
  EXPECT_EQ(0u, db_->cached_bytes());
}

TEST_F(CacheDbTest, LoadsOnlyVisitedRanges) {
  Populate(5000);
  size_t opened = db_->chunk_loads();
  ExpectSameFrom(MakeKey(100), 10);
  EXPECT_EQ(opened + 1, db_->chunk_loads());
  // a seek inside the loaded range does not load
  ExpectSameFrom(MakeKey(101), 10);
  EXPECT_EQ(opened + 1, db_->chunk_loads());
  // a full scan loads the rest, but only once
  ExpectSameFrom("");
  size_t loads = db_->chunk_loads();
  EXPECT_GT(loads, 5000 / CachedLevelDb::kChunkRecords);
  ExpectSameFrom("");
  ExpectSameFrom(MakeKey(4000), 300);
  EXPECT_EQ(loads, db_->chunk_loads());
}

TEST_F(CacheDbTest, SeeksMatchLevelDb) {
  Populate(3000);
  Rng rng(1);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  for (int i = 0; i < 300; ++i) {
    int k = rng(-5, 3100);
    string from = k < 0 ? string() : MakeKey(k);
    if (i % 4 == 1)
      from = from.substr(0, from.find(' '));  // a code prefix
    if (i % 4 == 2)
      from += "~";  // between records
    ExpectSameFrom(from, rng(0, 600));
  }
  ExpectSameFrom("\xff");
}

TEST_F(CacheDbTest, PrefixQueriesMatchLevelDb) {
  Populate(3000);
  Rng rng(4);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  vector<string> prefixes = {"", " ", "c", "c0", "zzz", "\xff"};
  for (int i = 0; i < 200; ++i) {
    string key = MakeKey(rng(0, 3100));
    prefixes.push_back(key.substr(0, rng(1, static_cast<int>(key.size()))));
  }
  for (const auto& prefix : prefixes) {
    // resume from a key within the prefix range, as LookupWords does
    string jump;
    if (rng(0, 1)) {
      auto from_ref = TraceQuery(ref_.get(), prefix, string());
      if (!from_ref.records.empty())
        jump =
            from_ref
                .records[rng(0, static_cast<int>(from_ref.records.size() - 1))]
                .first;
    }
    EXPECT_EQ(TraceQuery(ref_.get(), prefix, jump),
              TraceQuery(db_.get(), prefix, jump))
        << "prefix '" << prefix << "', jump '" << jump << "'";
  }
}

// Callers rely on Jump() and Reset() succeeding even when no record follows:
// UserDictionary's DFS lookup then reads the end of the db.
TEST_F(CacheDbTest, JumpAndResetReturnLikeLevelDb) {
  Populate(1000);
  for (const string& key :
       {string(), MakeKey(0), MakeKey(500), MakeKey(999), MakeKey(999) + "~",
        string("zzz"), string("\xff")}) {
    for (const string& prefix : {string(), string("c0100"), string("zzz")}) {
      auto a = ref_->Query(prefix);
      auto b = db_->Query(prefix);
      ASSERT_TRUE(a && b);
      EXPECT_EQ(a->Jump(key), b->Jump(key))
          << "jump '" << key << "', prefix '" << prefix << "'";
      EXPECT_EQ(a->exhausted(), b->exhausted())
          << "jump '" << key << "', prefix '" << prefix << "'";
      EXPECT_EQ(a->Reset(), b->Reset()) << "reset, prefix '" << prefix << "'";
      EXPECT_EQ(a->exhausted(), b->exhausted())
          << "reset, prefix '" << prefix << "'";
    }
  }
}

TEST_F(CacheDbTest, MetadataMatchesLevelDb) {
  Populate(10);
  ExpectSameFrom("");  // metadata keys are records of the full scan
  EXPECT_EQ(TraceQuery(ref_.get(), "\x01", string()),
            TraceQuery(db_.get(), "\x01", string()));
  string tick;
  EXPECT_TRUE(db_->MetaFetch("/tick", &tick));
  EXPECT_EQ("42", tick);
  // cached metadata stays up to date
  ASSERT_TRUE(db_->MetaUpdate("/tick", "43"));
  EXPECT_TRUE(db_->MetaFetch("/tick", &tick));
  EXPECT_EQ("43", tick);
}

TEST_F(CacheDbTest, WriteThroughCoveredRange) {
  Populate(1000);
  ExpectSameFrom("");  // load everything
  size_t loads = db_->chunk_loads();
  // in-place updates, shorter and longer
  Put(MakeKey(10), "c=1");
  Put(MakeKey(11), MakeValue(11) + " and then some more");
  // new keys, enough to trigger a compaction in one chunk
  for (int i = 0; i < 40; ++i)
    Put(MakeKey(500) + "#" + std::to_string(i), MakeValue(i));
  // erase an original and a new key; revive an erased one
  Del(MakeKey(20));
  Del(MakeKey(500) + "#7");
  Del(MakeKey(30));
  Put(MakeKey(30), MakeValue(5));
  ExpectSameFrom("");
  ExpectSameFrom(MakeKey(500), 50);
  EXPECT_EQ(loads, db_->chunk_loads());
  for (const string& key :
       {MakeKey(10), MakeKey(11), MakeKey(20), MakeKey(30), MakeKey(500) + "#3",
        MakeKey(500) + "#7", MakeKey(500) + "#99"})
    ExpectSameFetch(key);
}

TEST_F(CacheDbTest, RepeatedUpdatesStayBounded) {
  Populate(300);
  ExpectSameFrom("");
  size_t bytes = db_->cached_bytes();
  for (int i = 0; i < 10000; ++i)
    Put(MakeKey(i % 300), MakeValue(i) + string(i % 50, '#'));
  ExpectSameFrom("");
  // garbage left by replaced values is compacted away
  EXPECT_LT(db_->cached_bytes(), 3 * bytes);
}

TEST_F(CacheDbTest, WritesOutsideCoveredRangesAreNotCached) {
  Populate(2000);
  ExpectSameFrom(MakeKey(0), 10);
  size_t bytes = db_->cached_bytes();
  Put(MakeKey(1500), MakeValue(9));
  Put(MakeKey(1500) + "new", MakeValue(9));
  EXPECT_EQ(bytes, db_->cached_bytes());
  size_t loads = db_->chunk_loads();
  ExpectSameFetch(MakeKey(1500));  // a point read, loading nothing
  ExpectSameFetch(MakeKey(1500) + "new");
  EXPECT_EQ(loads, db_->chunk_loads());
  ExpectSameFrom(MakeKey(1490), 30);
}

// Writes in a transaction are visible to reads right away, as the learning
// code expects, and are undone on abort.
TEST_F(CacheDbTest, TransactionCommitAndAbort) {
  Populate(1000);
  ExpectSameFrom("");
  string key = MakeKey(100);
  string added = MakeKey(100) + "+";
  string outside = MakeKey(5000);  // in no loaded chunk yet

  for (bool commit : {false, true}) {
    SCOPED_TRACE(commit ? "commit" : "abort");
    ASSERT_TRUE(db_->BeginTransaction());
    ASSERT_TRUE(db_->Update(key, "c=77"));
    ASSERT_TRUE(db_->Update(added, "c=1"));
    ASSERT_TRUE(db_->Erase(MakeKey(101)));
    ASSERT_TRUE(db_->Update(outside, "c=5"));
    string value;
    ASSERT_TRUE(db_->Fetch(key, &value));
    EXPECT_EQ("c=77", value);
    ASSERT_TRUE(db_->Fetch(added, &value));
    EXPECT_EQ("c=1", value);
    EXPECT_FALSE(db_->Fetch(MakeKey(101), &value));
    ASSERT_TRUE(db_->Fetch(outside, &value));  // loads its chunk
    EXPECT_EQ("c=5", value);
    if (commit) {
      ASSERT_TRUE(db_->CommitTransaction());
      ASSERT_TRUE(ref_->Update(key, "c=77"));
      ASSERT_TRUE(ref_->Update(added, "c=1"));
      ASSERT_TRUE(ref_->Erase(MakeKey(101)));
      ASSERT_TRUE(ref_->Update(outside, "c=5"));
    } else {
      ASSERT_TRUE(db_->AbortTransaction());
    }
    ExpectSameFrom("");
    for (const string& k : {key, added, MakeKey(101), outside})
      ExpectSameFetch(k);
  }
}

// A write learned twice in one transaction builds on its own earlier write.
TEST_F(CacheDbTest, TransactionReadsItsOwnWrites) {
  Populate(10);
  ASSERT_TRUE(db_->BeginTransaction());
  string value;
  ASSERT_TRUE(db_->Update("new\tkey", "1"));
  ASSERT_TRUE(db_->Fetch("new\tkey", &value));
  ASSERT_TRUE(db_->Update("new\tkey", std::to_string(std::stoi(value) + 1)));
  ASSERT_TRUE(db_->CommitTransaction());
  ASSERT_TRUE(db_->Close());
  ASSERT_TRUE(db_->Open());
  ASSERT_TRUE(db_->Fetch("new\tkey", &value));
  EXPECT_EQ("2", value);
}

// Open() on an open db fails, and leaves the open transaction alone.
TEST_F(CacheDbTest, RejectedOpenKeepsTransaction) {
  Populate(100);
  ExpectSameFrom("");
  ASSERT_TRUE(db_->BeginTransaction());
  ASSERT_TRUE(db_->Update(MakeKey(10), "c=new"));
  EXPECT_FALSE(db_->Open());
  EXPECT_FALSE(db_->OpenReadOnly());
  string value;
  ASSERT_TRUE(db_->Fetch(MakeKey(10), &value));  // caches the range again
  ASSERT_TRUE(db_->CommitTransaction());
  ASSERT_TRUE(ref_->Update(MakeKey(10), "c=new"));
  ExpectSameFetch(MakeKey(10));
  ExpectSameFrom("");
}

// Writes into one range split its chunk and keep within the budget, even
// before any reopen: an empty db starts with one chunk reaching to the end.
TEST_F(CacheDbTest, WritesKeepChunksBounded) {
  db_->set_budget(1 << 16);
  Rng rng(5);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  for (int i = 0; i < 4096; ++i)
    Put(MakeKey(rng(0, 100000)), MakeValue(i));
  EXPECT_LE(db_->cached_bytes(), db_->budget());
  ExpectSameFrom("");
}

TEST_F(CacheDbTest, CloseDropsCache) {
  Populate(1000);
  ExpectSameFrom("");
  EXPECT_GT(db_->cached_bytes(), 0u);
  ASSERT_TRUE(db_->Close());
  EXPECT_EQ(0u, db_->chunk_count());
  EXPECT_EQ(0u, db_->cached_bytes());
  ASSERT_TRUE(db_->Open());
  ExpectSameFrom("");
}

TEST_F(CacheDbTest, AccessorBecomesInertAfterDbDestruction) {
  Put(MakeKey(0), MakeValue(0));
  auto accessor = db_->Query(MakeKey(0));
  ASSERT_TRUE(accessor);
  ASSERT_FALSE(accessor->exhausted());
  weak<CachedLevelDb> owner = db_;
  db_.reset();
  ASSERT_TRUE(owner.expired());
  owner.reset();

  EXPECT_TRUE(accessor->exhausted());
  EXPECT_FALSE(accessor->failed());
  EXPECT_FALSE(accessor->Reset());
  EXPECT_FALSE(accessor->Jump(MakeKey(0)));
  string key, value;
  EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
}

TEST_F(CacheDbTest, ReleaseAccessorsAfterCloseAndDbDestruction) {
  Put(MakeKey(0), MakeValue(0));
  auto first = db_->Query(MakeKey(0));
  auto second = db_->Query("");
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_TRUE(db_->Close());
  db_.reset();
  first.reset();
  second.reset();
}

TEST_F(CacheDbTest, AccessorSurvivesWritesAndReopen) {
  Populate(1000);
  auto accessor = db_->Query("");
  ASSERT_TRUE(accessor);
  accessor->Jump(MakeKey(100));
  string key;
  string value;
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(100), key);
  // the current record (MakeKey(101)) is erased, the chunk is compacted
  Del(MakeKey(101));
  for (int i = 0; i < 40; ++i)
    Put(MakeKey(90) + "#" + std::to_string(i), MakeValue(i));
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(102), key);
  EXPECT_EQ(MakeValue(102), value);
  // all chunks are dropped
  ASSERT_TRUE(db_->Close());
  EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
  ASSERT_TRUE(db_->Open());
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(103), key);
  accessor.reset();
  ExpectSameFrom("");
}

// Restore() drops the cache while accessors are on it; they re-seek into the
// restored records instead of reading freed chunks.
TEST_F(CacheDbTest, AccessorSurvivesRestore) {
  Populate(1000);
  const path snapshot{"cache_db_test.userdb.txt"};
  ASSERT_TRUE(db_->Backup(snapshot));
  auto accessor = db_->Query("");
  ASSERT_TRUE(accessor);
  accessor->Jump(MakeKey(100));
  // a chunk dropped while pinned, kept for the accessor
  ASSERT_TRUE(db_->BeginTransaction());
  ASSERT_TRUE(db_->Update(MakeKey(101), "pending"));
  ASSERT_TRUE(db_->AbortTransaction());
  string key;
  string value;
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(100), key);
  ASSERT_TRUE(db_->Update(MakeKey(101), "changed"));
  ASSERT_TRUE(db_->Restore(snapshot));
  EXPECT_EQ(0u, db_->cached_bytes());
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(101), key);
  EXPECT_EQ(MakeValue(101), value);
  accessor.reset();
  ExpectSameFrom("");
  std::filesystem::remove(snapshot);
}

// A transaction writing into ranges loaded only while it is open still
// leaves chunks within bounds and the cache within budget.
TEST_F(CacheDbTest, ColdLoadInTransactionStaysBounded) {
  db_->set_budget(1 << 16);
  Rng rng(6);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  ASSERT_TRUE(db_->BeginTransaction());
  std::map<string, string> written;
  for (int i = 0; i < 4096; ++i) {
    string key = MakeKey(rng(0, 100000));
    ASSERT_TRUE(db_->Update(key, MakeValue(i)));
    written[key] = MakeValue(i);
  }
  {
    auto accessor = db_->Query("");
    string key;
    string value;
    ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  }
  ASSERT_TRUE(db_->CommitTransaction());
  for (const auto& [k, v] : written)
    ASSERT_TRUE(ref_->Update(k, v));
  EXPECT_LE(db_->cached_bytes(), db_->budget());
  ExpectSameFrom("");
}

// A failed load isn't tried again on every seek, only after a delay.
TEST_F(CacheDbTest, FailedLoadsAreNotRepeatedUntilDelayPasses) {
  CacheDb<FlakyLevelDb> db(path{"cache_db_flaky_test.userdb"}, "cache_db_test");
  db.Remove();
  ASSERT_TRUE(db.Open());
  for (int i = 0; i < 900; ++i)
    ASSERT_TRUE(db.Update(MakeKey(i), MakeValue(i)));
  ASSERT_TRUE(db.Close());
  ASSERT_TRUE(db.Open());
  db.set_retry_delay(std::chrono::hours(1));
  string key;
  string value;
  auto accessor = db.Query(MakeKey(0));  // loads the first chunk
  ASSERT_FALSE(accessor->failed());

  db.fail_after = 0;
  db.queries = 0;
  for (int i = 300; i < 900; ++i) {
    accessor = db.Query("");
    accessor->Jump(MakeKey(i));
    EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
    EXPECT_TRUE(accessor->exhausted());
    EXPECT_TRUE(accessor->failed());
  }
  EXPECT_EQ(1u, db.queries);

  // loaded ranges and point reads still work
  EXPECT_EQ(1u, ScanFrom(&db, MakeKey(5), 1).size());
  ASSERT_TRUE(db.Fetch(MakeKey(500), &value));
  EXPECT_EQ(MakeValue(500), value);

  // the error is gone, but the delay is not over
  db.fail_after = SIZE_MAX;
  EXPECT_TRUE(ScanFrom(&db, MakeKey(500), 1).empty());
  // once it is, the same accessor recovers
  db.set_retry_delay(std::chrono::milliseconds(0));
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(899), key);
  EXPECT_FALSE(accessor->failed());
  accessor.reset();

  // reopening ends the delay
  db.set_retry_delay(std::chrono::hours(1));
  db.fail_after = 0;
  EXPECT_TRUE(ScanFrom(&db, MakeKey(300), 1).empty());
  db.fail_after = SIZE_MAX;
  ASSERT_TRUE(db.Close());
  ASSERT_TRUE(db.Open());
  EXPECT_EQ(1u, ScanFrom(&db, MakeKey(300), 1).size());
  db.Close();
  db.Remove();
}

// A range that could only be read in part is not cached as if complete.
TEST_F(CacheDbTest, ReadErrorsAreNotCached) {
  auto db = std::make_shared<CacheDb<FlakyLevelDb>>(
      path{"cache_db_flaky_test.userdb"}, "cache_db_test");
  db->set_retry_delay(std::chrono::milliseconds(0));
  db->Remove();
  ASSERT_TRUE(db->Open());
  for (int i = 0; i < 600; ++i)
    ASSERT_TRUE(db->Update(MakeKey(i), MakeValue(i)));
  ASSERT_TRUE(db->Close());
  ASSERT_TRUE(db->Open());
  string value;
  db->fail_after = 10;
  db->Fetch(MakeKey(300), &value);  // the read fails partway
  db->fail_after = SIZE_MAX;
  ASSERT_TRUE(db->Fetch(MakeKey(400), &value));
  EXPECT_EQ(MakeValue(400), value);
  auto accessor = db->Query(MakeKey(399));
  string key;
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(399), key);
  accessor.reset();

  // while range reads fail, a point read still finds the record
  ASSERT_TRUE(db->Close());
  ASSERT_TRUE(db->Open());
  db->fail_after = 10;
  ASSERT_TRUE(db->Fetch(MakeKey(300), &value));
  EXPECT_EQ(MakeValue(300), value);
  // The ten records before the read-ahead failure are still available.
  accessor = db->Query("");
  ASSERT_TRUE(accessor->Jump(MakeKey(300)));
  db->fail_after = 0;
  for (int i = 300; i < 310; ++i) {
    ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
    EXPECT_EQ(MakeKey(i), key);
    EXPECT_EQ(MakeValue(i), value);
  }
  EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
  EXPECT_TRUE(accessor->failed());
  db->fail_after = SIZE_MAX;
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(310), key);
  EXPECT_FALSE(accessor->failed());
  ASSERT_TRUE(accessor->Jump("\xff"));
  EXPECT_FALSE(accessor->GetNextRecord(&key, &value));  // the end
  EXPECT_FALSE(accessor->failed());
  accessor.reset();
  db->Close();
  db->Remove();
}

TEST_F(CacheDbTest, FailedBackupKeepsLastSnapshot) {
  CacheDb<FlakyLevelDb> db(path{"backup_read_error.userdb"}, "backup");
  db.set_retry_delay(std::chrono::milliseconds(0));
  db.Remove();
  ASSERT_TRUE(db.Open());
  for (int i = 0; i < 300; ++i)
    ASSERT_TRUE(db.Update(MakeKey(i), MakeValue(i)));
  const path snapshot{"backup_read_error.userdb.txt"};
  ASSERT_TRUE(db.Backup(snapshot));
  auto contents = [&] {
    std::ifstream input(snapshot.c_str(), std::ios::binary);
    return string(std::istreambuf_iterator<char>(input), {});
  };
  const string previous = contents();
  ASSERT_NE(string::npos, previous.find(MakeKey(299)));
  ASSERT_TRUE(db.Close());
  ASSERT_TRUE(db.Open());
  db.Query("");  // warm the first chunk so the backup fails partway through
  db.fail_after = 0;
  ASSERT_TRUE(db.Update(MakeKey(0), "replacement"));
  EXPECT_FALSE(db.Backup(snapshot));
  EXPECT_EQ(previous, contents());
  db.fail_after = SIZE_MAX;
  EXPECT_TRUE(db.Backup(snapshot));
  EXPECT_NE(string::npos, contents().find("replacement"));
  db.Close();
  db.Remove();
  std::filesystem::remove(snapshot);
}

// Rolling back a transaction never takes a failed read for a deletion.
TEST_F(CacheDbTest, RollbackAfterReadErrorKeepsRecords) {
  auto db = std::make_shared<CacheDb<FlakyLevelDb>>(
      path{"cache_db_flaky_test.userdb"}, "cache_db_test");
  db->Remove();
  ASSERT_TRUE(db->Open());
  for (int i = 0; i < 300; ++i)
    ASSERT_TRUE(db->Update(MakeKey(i), MakeValue(i)));
  ASSERT_TRUE(db->Close());
  ASSERT_TRUE(db->Open());
  ScanFrom(db.get(), "", 1000);  // load everything
  ASSERT_TRUE(db->BeginTransaction());
  ASSERT_TRUE(db->Update(MakeKey(10), "c=new"));
  db->fail_fetches = true;
  ASSERT_TRUE(db->AbortTransaction());
  db->fail_fetches = false;
  string value;
  ASSERT_TRUE(db->Fetch(MakeKey(10), &value));
  EXPECT_EQ(MakeValue(10), value);
  auto records = ScanFrom(db.get(), MakeKey(10), 1);
  ASSERT_EQ(1u, records.size());
  EXPECT_EQ(MakeValue(10), records[0].second);
  db->Close();
  db->Remove();
}

TEST_F(CacheDbTest, RolledBackChunkStaysChargedUntilLastPinIsReleased) {
  ASSERT_TRUE(db_->Update("word", "original"));
  auto first = db_->Query("word");
  auto second = db_->Query("word");
  ASSERT_TRUE(db_->BeginTransaction());
  ASSERT_TRUE(db_->Update("word", string(16384, 'x')));
  const size_t pinned_bytes = db_->cached_bytes();
  ASSERT_GT(pinned_bytes, 0u);

  ASSERT_TRUE(db_->AbortTransaction());
  first.reset();
  EXPECT_EQ(pinned_bytes, db_->cached_bytes());
  second.reset();
  EXPECT_EQ(0u, db_->cached_bytes());
}

TEST_F(CacheDbTest, BudgetIsRespected) {
  Populate(5000);
  ExpectSameFrom(MakeKey(0), 1);
  size_t one_chunk = db_->cached_bytes();
  db_->set_budget(db_->cached_bytes() + 3 * one_chunk);
  ExpectSameFrom("");
  // at most the budget plus one chunk
  EXPECT_LE(db_->cached_bytes(), db_->budget() + 2 * one_chunk);
  EXPECT_LE(db_->chunk_count(), 5u);
}

TEST_F(CacheDbTest, TinyBudgetStaysCorrect) {
  Populate(3000);
  db_->set_budget(1);
  Rng rng(2);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  for (int i = 0; i < 100; ++i) {
    int k = rng(0, 3000);
    ExpectSameFrom(MakeKey(k), 700);
    Put(MakeKey(k), MakeValue(i));
  }
  ExpectSameFrom("");
}

TEST_F(CacheDbTest, PinnedChunkSurvivesEviction) {
  Populate(3000);
  db_->set_budget(1);
  auto accessor = db_->Query("");
  ASSERT_TRUE(accessor->Jump(MakeKey(100)));
  // load many other chunks, evicting everything unpinned
  ExpectSameFrom(MakeKey(2000));
  ExpectSameFrom(MakeKey(1000), 500);
  size_t loads = db_->chunk_loads();
  string key;
  string value;
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(100), key);
  ASSERT_TRUE(accessor->GetNextRecord(&key, &value));
  EXPECT_EQ(MakeKey(101), key);
  EXPECT_EQ(loads, db_->chunk_loads());  // its chunk was not reloaded
}

TEST_F(CacheDbTest, ScanDoesNotEvictHotChunk) {
  Populate(20000);
  ExpectSameFrom(MakeKey(0), 1);
  size_t one_chunk = db_->cached_bytes();
  db_->set_budget(db_->cached_bytes() + 8 * one_chunk);
  // a few hot chunks, used repeatedly
  for (int round = 0; round < 3; ++round)
    for (int k : {0, 1000, 2000})
      ExpectSameFrom(MakeKey(k), 1);
  size_t loads = db_->chunk_loads();
  // a long scan through many cold chunks
  ExpectSameFrom(MakeKey(5000), 10000);
  size_t scan_loads = db_->chunk_loads() - loads;
  EXPECT_GT(scan_loads, 30u);
  // hot chunks are still cached
  for (int k : {0, 1000, 2000}) {
    size_t before = db_->chunk_loads();
    ExpectSameFrom(MakeKey(k), 1);
    EXPECT_EQ(before, db_->chunk_loads())
        << "hot chunk reloaded: " << k << " chunks=" << db_->chunk_count();
  }
  EXPECT_EQ(loads + scan_loads, db_->chunk_loads());
}

TEST_F(CacheDbTest, ResumeAfterEviction) {
  Populate(3000);
  db_->set_budget(1);
  auto first = ScanFrom(db_.get(), MakeKey(100), 10);
  ExpectSameFrom(MakeKey(2500), 600);  // evicts the first range
  auto again = ScanFrom(db_.get(), first.back().first, 10);
  EXPECT_EQ(first.back(), again.front());
  ExpectSameFrom(first.back().first, 10);
}

TEST_F(CacheDbTest, DifferentialFuzz) {
  Populate(2000);
  Rng rng(3);
  SCOPED_TRACE("random seed: " + std::to_string(rng.seed()));
  auto pick = [&](int n) { return rng(0, n); };
  for (int budget : {1 << 30, 60000, 1}) {
    db_->set_budget(budget);
    bool in_txn = false;
    // in a transaction, the reference's values before it, to restore on abort
    std::map<string, std::optional<string>> undo;
    auto remember = [&](const string& key) {
      string old;
      if (!undo.count(key))
        undo[key] =
            ref_->Fetch(key, &old) ? std::optional<string>(old) : std::nullopt;
    };
    for (int step = 0; step < 3000; ++step) {
      int op = pick(9);
      string key = MakeKey(pick(2300));
      if (pick(3) == 0)
        key += "+" + std::to_string(pick(5));
      if (op <= 2) {
        string value = MakeValue(pick(9999)) + string(pick(30), '#');
        if (in_txn)
          remember(key);
        Put(key, value);
      } else if (op == 3) {
        if (in_txn)
          remember(key);
        Del(key);
      } else if (op == 4) {
        if (!in_txn) {
          ASSERT_TRUE(db_->BeginTransaction());
          in_txn = true;
        } else if (pick(1)) {
          ASSERT_TRUE(db_->CommitTransaction());
          undo.clear();
          in_txn = false;
        } else {
          ASSERT_TRUE(db_->AbortTransaction());
          for (auto& [k, old] : undo) {
            if (old)
              ASSERT_TRUE(ref_->Update(k, *old));
            else
              ASSERT_TRUE(ref_->Erase(k));
          }
          undo.clear();
          in_txn = false;
        }
      } else if (op == 5) {
        ExpectSameFetch(key);
      } else if (op == 6) {
        string prefix = key.substr(0, pick(static_cast<int>(key.size())));
        EXPECT_EQ(TraceQuery(ref_.get(), prefix, string()),
                  TraceQuery(db_.get(), prefix, string()))
            << "prefix '" << prefix << "'";
      } else {
        ExpectSameFrom(key, pick(400));
      }
      if (HasFailure())
        return;
    }
    if (in_txn) {
      ASSERT_TRUE(db_->AbortTransaction());
      for (auto& [k, old] : undo) {
        if (old)
          ASSERT_TRUE(ref_->Update(k, *old));
        else
          ASSERT_TRUE(ref_->Erase(k));
      }
    }
    ExpectSameFrom("");
  }
}
