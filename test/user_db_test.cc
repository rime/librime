//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-03 GONG Chen <chen.sst@gmail.com>
//
#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>
#include <leveldb/env.h>

#include <rime/algo/syllabifier.h>
#include <rime/dict/text_db.h>
#include <rime/dict/user_db.h>

using namespace rime;

using TestDb = UserDbWrapper<TextDb>;

TEST(RimeUserDbTest, BufferedBackupRoundTrip) {
  TestDb db(path{"buffered_db.txt"}, "buffered_db");
  const path snapshot{"buffered_db.userdb.txt"};
  db.Remove();
  ASSERT_TRUE(db.Open());
  ASSERT_TRUE(db.MetaUpdate("/tick", "123"));
  const string key = "zhong guo \t中国";
  const string value = "c=3 d=0.5 t=123";
  ASSERT_TRUE(db.Update(key, value));
  ASSERT_TRUE(db.Backup(snapshot));
  ASSERT_TRUE(db.Erase(key));
  ASSERT_TRUE(db.MetaUpdate("/tick", "0"));
  ASSERT_TRUE(db.Restore(snapshot));
  string actual;
  ASSERT_TRUE(db.MetaFetch("/tick", &actual));
  EXPECT_EQ("123", actual);
  ASSERT_TRUE(db.Fetch(key, &actual));
  EXPECT_EQ(value, actual);
  ASSERT_TRUE(db.Close());
  db.Remove();
  std::filesystem::remove(snapshot);
}

TEST(RimeUserDbTest, ReportsBackupWriteFailure) {
  TestDb db(path{"failed_write_db.txt"}, "failed_write_db");
  db.Remove();
  ASSERT_TRUE(db.Open());
  ASSERT_TRUE(db.Update("a \t字", "c=1"));
  EXPECT_FALSE(db.TextDb::Backup(path{"."}));
#ifdef __linux__
  // A small snapshot can fit in the stream buffer until close().
  const path full{"/dev/full"};
  std::error_code ec;
  if (std::filesystem::is_character_file(full, ec))
    EXPECT_FALSE(db.TextDb::Backup(full));
#endif
  ASSERT_TRUE(db.Close());
  db.Remove();
}

TEST(RimeUserDbTest, AccessRecordByKey) {
  TestDb db(path{"user_db_test.txt"}, "user_db_test");
  if (db.Exists())
    db.Remove();
  ASSERT_FALSE(db.Exists());
  db.Open();
  EXPECT_TRUE(db.loaded());
  EXPECT_TRUE(db.Update("abc", "ZYX"));
  EXPECT_TRUE(db.Update("zyx", "CBA"));
  EXPECT_TRUE(db.Update("zyx", "ABC"));
  string value;
  EXPECT_TRUE(db.Fetch("abc", &value));
  EXPECT_EQ("ZYX", value);
  value.clear();
  EXPECT_TRUE(db.Fetch("zyx", &value));
  EXPECT_EQ("ABC", value);
  value.clear();
  EXPECT_FALSE(db.Fetch("wvu", &value));
  EXPECT_TRUE(value.empty());
  value.clear();
  EXPECT_TRUE(db.Erase("zyx"));
  EXPECT_FALSE(db.Fetch("zyx", &value));
  EXPECT_TRUE(value.empty());
  EXPECT_TRUE(db.Close());
  ASSERT_FALSE(db.loaded());
}

TEST(RimeUserDbTest, Query) {
  TestDb db(path{"user_db_test.txt"}, "user_db_test");
  if (db.Exists())
    db.Remove();
  ASSERT_FALSE(db.Exists());
  db.Open();
  EXPECT_TRUE(db.Update("abc", "ZYX"));
  EXPECT_TRUE(db.Update("abc\tdef", "ZYX WVU"));
  EXPECT_TRUE(db.Update("zyx", "ABC"));
  EXPECT_TRUE(db.Update("wvu", "DEF"));
  {
    an<DbAccessor> accessor = db.Query("abc");
    ASSERT_TRUE(bool(accessor));
    EXPECT_FALSE(accessor->exhausted());
    string key;
    string value;
    EXPECT_TRUE(accessor->GetNextRecord(&key, &value));
    EXPECT_EQ("abc", key);
    EXPECT_EQ("ZYX", value);
    key.clear();
    value.clear();
    EXPECT_TRUE(accessor->GetNextRecord(&key, &value));
    EXPECT_EQ("abc\tdef", key);
    EXPECT_EQ("ZYX WVU", value);
    key.clear();
    value.clear();
    EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
    // key, value contain invalid contents
    EXPECT_EQ("", key);
    EXPECT_EQ("", value);
  }
  {
    an<DbAccessor> accessor = db.Query("wvu\tt");
    ASSERT_TRUE(bool(accessor));
    EXPECT_TRUE(accessor->exhausted());
    string key;
    string value;
    EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
  }
  {
    an<DbAccessor> accessor = db.Query("z");
    ASSERT_TRUE(bool(accessor));
    EXPECT_FALSE(accessor->exhausted());
    string key;
    string value;
    EXPECT_TRUE(accessor->GetNextRecord(&key, &value));
    EXPECT_EQ("zyx", key);
    EXPECT_EQ("ABC", value);
    EXPECT_FALSE(accessor->GetNextRecord(&key, &value));
  }
  db.Close();
}

TEST(RimeUserDbValueTest, UnpackFields) {
  UserDbValue v;
  ASSERT_TRUE(v.Unpack("  t=42 unknown=abc  c=1 ignored d=12345 c=-2 "));
  EXPECT_EQ(42u, v.tick);
  EXPECT_EQ(-2, v.commits);
  EXPECT_EQ(10000.0, v.dee);
  EXPECT_FALSE(v.Unpack("c=invalid"));
  EXPECT_FALSE(v.Unpack("t="));
}

TEST(RimeUserDbValueTest, UnpackPreservesMissingFieldsAndNumericPrefixes) {
  UserDbValue v("c=2 d=0.5 t=99");
  ASSERT_TRUE(v.Unpack(""));
  ASSERT_TRUE(v.Unpack("   unknown=value  missing  "));
  EXPECT_EQ(2, v.commits);
  EXPECT_EQ(0.5, v.dee);
  EXPECT_EQ(99u, v.tick);
  ASSERT_TRUE(v.Unpack("c=+12extra  d=1.25e-2"));
  EXPECT_EQ(12, v.commits);
  EXPECT_DOUBLE_EQ(0.0125, v.dee);
  EXPECT_EQ(99u, v.tick);
  EXPECT_FALSE(v.Unpack("c=3 d=bad t=1"));
  EXPECT_EQ(3, v.commits);
  EXPECT_EQ(99u, v.tick);
}

TEST(RimeUserDbValueTest, Denormal) {
  const string denormal_entry = "c=16 d=9.88131e-324 t=1449225";
  UserDbValue v(denormal_entry);
  EXPECT_EQ(16, v.commits);
  EXPECT_EQ(1449225u, v.tick);
  EXPECT_GE(v.dee, 0.0);
  EXPECT_FALSE(std::isnan(v.dee));
}

TEST(RimeUserDbTest, RecoverFromCorruptedDb) {
  UserDb::Component* component = UserDb::Require("userdb");
  ASSERT_TRUE(component);
  the<Db> db(component->Create("user_db_test"));
  ASSERT_TRUE(db);
  // Remove() cannot delete the lost/ directory RepairDB may have left
  // behind, so remove the whole directory for a deterministic fixture.
  std::filesystem::remove_all(db->file_path());
  ASSERT_FALSE(db->Exists());
  db->Open();
  ASSERT_TRUE(db->loaded());
  EXPECT_TRUE(db->Update("abc", "ZYX"));
  EXPECT_TRUE(db->Update("zyx", "ABC"));
  EXPECT_TRUE(db->Close());

  // simulate corruption: CURRENT refers to a removed manifest
  {
    std::ofstream current((db->file_path() / "CURRENT").string(),
                          std::ios::binary | std::ios::trunc);
    current << "MANIFEST-99999999\n";
  }
  // the corrupted db is automatically repaired on open
  EXPECT_TRUE(db->Open());
  ASSERT_TRUE(db->loaded());
  string value;
  EXPECT_TRUE(db->Fetch("abc", &value));
  EXPECT_EQ("ZYX", value);
  value.clear();
  EXPECT_TRUE(db->Fetch("zyx", &value));
  EXPECT_EQ("ABC", value);
  db->Close();
  std::filesystem::remove_all(db->file_path());
}

TEST(RimeUserDbTest, SkipRecoveryWhenDbIsLocked) {
  UserDb::Component* component = UserDb::Require("userdb");
  ASSERT_TRUE(component);
  the<Db> db(component->Create("user_db_locked"));
  ASSERT_TRUE(db);
  std::filesystem::remove_all(db->file_path());
  db->Open();
  ASSERT_TRUE(db->loaded());
  EXPECT_TRUE(db->Update("abc", "ZYX"));
  EXPECT_TRUE(db->Close());

  // simulate corruption: CURRENT refers to a removed manifest
  {
    std::ofstream current((db->file_path() / "CURRENT").string(),
                          std::ios::binary | std::ios::trunc);
    current << "MANIFEST-99999999\n";
  }
  // another process holding the db lock blocks the repair
  leveldb::FileLock* lock = nullptr;
  auto lock_status = leveldb::Env::Default()->LockFile(
      (db->file_path() / "LOCK").string(), &lock);
  ASSERT_TRUE(lock_status.ok());
  EXPECT_FALSE(db->Open());
  EXPECT_FALSE(db->loaded());
  leveldb::Env::Default()->UnlockFile(lock);

  // the lock is released; the next open repairs the db
  EXPECT_TRUE(db->Open());
  ASSERT_TRUE(db->loaded());
  string value;
  EXPECT_TRUE(db->Fetch("abc", &value));
  EXPECT_EQ("ZYX", value);
  db->Close();
  std::filesystem::remove_all(db->file_path());
}
