//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2014-12-04 Chen Gong <chen.sst@gmail.com>
//

#include <leveldb/cache.h>
#include <leveldb/db.h>
#include <leveldb/env.h>
#include <leveldb/write_batch.h>

#include <rime/common.h>
#include <rime/dict/level_db.h>
#include <rime/dict/user_db.h>
#include <rime/service.h>

#include <algorithm>
#include <memory>
#include <optional>

namespace rime {

static const char* kMetaCharacter = "\x01";

static leveldb::Cache* SharedBlockCache() {
  // CacheDb serves most reads of user dbs from memory, so LevelDB mostly
  // loads ranges and writes. Share one small block cache across all user dbs
  // instead of letting each allocate its default 8MB cache.
  static leveldb::Cache* cache = leveldb::NewLRUCache(2 << 20);
  return cache;
}

struct LevelDbCursor {
  leveldb::Iterator* iterator = nullptr;

  LevelDbCursor(leveldb::DB* db) {
    leveldb::ReadOptions options;
    options.fill_cache = false;
    iterator = db->NewIterator(options);
  }

  ~LevelDbCursor() { Release(); }

  bool IsValid() const { return iterator && iterator->Valid(); }

  bool Failed() const { return iterator && !iterator->status().ok(); }

  string GetKey() const { return iterator->key().ToString(); }

  string GetValue() const { return iterator->value().ToString(); }

  void Next() const { iterator->Next(); }

  bool Jump(const string& key) const {
    if (!iterator) {
      return false;
    }
    iterator->Seek(key);
    return true;
  }

  void Release() {
    delete iterator;
    iterator = nullptr;
  }
};

struct LevelDbWrapper {
  leveldb::DB* ptr = nullptr;
  leveldb::WriteBatch batch;
  // The batch's latest write of each key, for point reads to see; none:
  // erased. A WriteBatch can't be looked up.
  hash_map<string, std::optional<string>> pending;
  vector<weak<LevelDbCursor>> cursors;

  leveldb::Status Open(const path& file_path, bool readonly) {
    leveldb::Options options;
    options.create_if_missing = !readonly;
    options.block_cache = SharedBlockCache();
    // user dict writes are small and frequent; a 4MB default memtable is
    // overkill and would be freed only on flush
    options.write_buffer_size = 2 << 20;
    return leveldb::DB::Open(options, file_path.string(), &ptr);
  }

  void Release() {
    // LevelDB 要求 Iterator 先于 DB 析构；Lua 可以在 close 后仍持有 Accessor。
    for (auto& weak_cursor : cursors) {
      if (auto cursor = weak_cursor.lock())
        cursor->Release();
    }
    cursors.clear();
    delete ptr;
    ptr = nullptr;
  }

  an<LevelDbCursor> CreateCursor() {
    cursors.erase(std::remove_if(cursors.begin(), cursors.end(),
                                 [](const weak<LevelDbCursor>& cursor) {
                                   return cursor.expired();
                                 }),
                  cursors.end());
    auto cursor = New<LevelDbCursor>(ptr);
    cursors.push_back(cursor);
    return cursor;
  }

  bool Fetch(const string& key, string* value) const {
    auto it = pending.find(key);
    if (it != pending.end()) {
      if (it->second)
        *value = *it->second;
      return it->second.has_value();
    }
    auto status = ptr->Get(leveldb::ReadOptions(), key, value);
    return status.ok();
  }

  bool Update(const string& key, const string& value, bool write_batch) {
    if (write_batch) {
      batch.Put(key, value);
      pending[key] = value;
      return true;
    }
    auto status = ptr->Put(leveldb::WriteOptions(), key, value);
    return status.ok();
  }

  bool Erase(const string& key, bool write_batch) {
    if (write_batch) {
      batch.Delete(key);
      pending[key] = std::nullopt;
      return true;
    }
    auto status = ptr->Delete(leveldb::WriteOptions(), key);
    return status.ok();
  }

  void ClearBatch() {
    batch.Clear();
    pending.clear();
  }

  bool CommitBatch() {
    auto status = ptr->Write(leveldb::WriteOptions(), &batch);
    return status.ok();
  }
};

// LevelDbAccessor members

LevelDbAccessor::LevelDbAccessor() = default;

LevelDbAccessor::LevelDbAccessor(an<LevelDbCursor> cursor, const string& prefix)
    : DbAccessor(prefix),
      cursor_(cursor),
      is_metadata_query_(prefix == kMetaCharacter) {
  Reset();
}

LevelDbAccessor::~LevelDbAccessor() = default;

bool LevelDbAccessor::Reset() {
  return cursor_ && cursor_->Jump(prefix_);
}

bool LevelDbAccessor::Jump(const string& key) {
  return cursor_ && cursor_->Jump(key);
}

bool LevelDbAccessor::GetNextRecord(string* key, string* value) {
  if (!cursor_ || !cursor_->IsValid() || !key || !value)
    return false;
  *key = cursor_->GetKey();
  if (!MatchesPrefix(*key)) {
    return false;
  }
  if (is_metadata_query_) {
    key->erase(0, 1);  // remove meta character
  }
  *value = cursor_->GetValue();
  cursor_->Next();
  return true;
}

bool LevelDbAccessor::failed() {
  return cursor_ && cursor_->Failed();
}

bool LevelDbAccessor::exhausted() {
  return !cursor_ || !cursor_->IsValid() || !MatchesPrefix(cursor_->GetKey());
}

// LevelDb members

LevelDb::LevelDb(const path& file_path,
                 const string& db_name,
                 const string& db_type)
    : Db(file_path, db_name), db_type_(db_type) {}

LevelDb::~LevelDb() {
  if (loaded())
    Close();
}

void LevelDb::Initialize() {
  db_ = std::make_unique<LevelDbWrapper>();
}

an<DbAccessor> LevelDb::QueryMetadata() {
  return Query(kMetaCharacter);
}

an<DbAccessor> LevelDb::QueryAll() {
  an<DbAccessor> all = Query("");
  if (all)
    all->Jump(" ");  // skip metadata
  return all;
}

an<DbAccessor> LevelDb::Query(const string& key) {
  if (!loaded())
    return nullptr;
  return New<LevelDbAccessor>(db_->CreateCursor(), key);
}

bool LevelDb::Fetch(const string& key, string* value) {
  if (!value || !loaded())
    return false;
  return db_->Fetch(key, value);
}

bool LevelDb::Update(const string& key, const string& value) {
  if (!loaded() || readonly())
    return false;
  DLOG(INFO) << "update db entry: " << key << " => " << value;
  return db_->Update(key, value, in_transaction());
}

bool LevelDb::Erase(const string& key) {
  if (!loaded() || readonly())
    return false;
  DLOG(INFO) << "erase db entry: " << key;
  return db_->Erase(key, in_transaction());
}

bool LevelDb::Backup(const path& snapshot_file) {
  if (!loaded())
    return false;
  LOG(INFO) << "backing up db '" << name() << "' to " << snapshot_file;
  // TODO(chen): suppose we only use this method for user dbs.
  bool success = UserDbHelper(this).UniformBackup(snapshot_file);
  if (!success) {
    LOG(ERROR) << "failed to create snapshot file '" << snapshot_file
               << "' for db '" << name() << "'.";
  }
  return success;
}

bool LevelDb::Restore(const path& snapshot_file) {
  if (!loaded() || readonly())
    return false;
  // TODO(chen): suppose we only use this method for user dbs.
  bool success = UserDbHelper(this).UniformRestore(snapshot_file);
  if (!success) {
    LOG(ERROR) << "failed to restore db '" << name() << "' from '"
               << snapshot_file << "'.";
  }
  return success;
}

bool LevelDb::Recover() {
  LOG(INFO) << "trying to recover db '" << name() << "'.";
  // RepairDB() does not acquire the database lock itself; hold it so that
  // no other process can open, modify or repair the db while files are
  // being rewritten or archived.
  leveldb::FileLock* lock = nullptr;
  auto lock_status =
      leveldb::Env::Default()->LockFile((file_path() / "LOCK").string(), &lock);
  if (!lock_status.ok()) {
    LOG(WARNING) << "cannot lock db '" << name()
                 << "' for repair: " << lock_status.ToString()
                 << "; skip recovery.";
    return false;
  }
  leveldb::Options options;
  options.block_cache = SharedBlockCache();
  auto status = leveldb::RepairDB(file_path().string(), options);
  leveldb::Env::Default()->UnlockFile(lock);
  if (status.ok()) {
    LOG(INFO) << "repair finished.";
    return true;
  }
  LOG(ERROR) << "db recovery failed: " << status.ToString();
  return false;
}

bool LevelDb::Remove() {
  if (loaded()) {
    LOG(ERROR) << "attempt to remove opened db '" << name() << "'.";
    return false;
  }
  auto status = leveldb::DestroyDB(file_path().string(), leveldb::Options());
  if (!status.ok()) {
    LOG(ERROR) << "Error removing db '" << name() << "': " << status.ToString();
    return false;
  }
  return true;
}

bool LevelDb::Open() {
  if (loaded())
    return false;
  Initialize();
  readonly_ = false;
  auto status = db_->Open(file_path(), readonly_);
  loaded_ = status.ok();

  if (!loaded_ && status.IsCorruption()) {
    // The db may be corrupted by an interrupted write, leaving CURRENT
    // dangling. Try to salvage the data before giving up.
    LOG(WARNING) << "db '" << name() << "' is corrupted: " << status.ToString()
                 << "; trying to recover.";
    if (Recover()) {
      status = db_->Open(file_path(), readonly_);
      loaded_ = status.ok();
    }
  }

  if (loaded_) {
    string db_name;
    if (!MetaFetch("/db_name", &db_name)) {
      if (!CreateMetadata()) {
        LOG(ERROR) << "error creating metadata.";
        Close();
      }
    }
  } else {
    LOG(ERROR) << "Error opening db '" << name() << "': " << status.ToString();
  }
  return loaded_;
}

bool LevelDb::OpenReadOnly() {
  if (loaded())
    return false;
  Initialize();
  readonly_ = true;
  auto status = db_->Open(file_path(), readonly_);
  loaded_ = status.ok();

  if (!loaded_) {
    LOG(ERROR) << "Error opening db '" << name() << "' read-only.";
  }
  return loaded_;
}

bool LevelDb::Close() {
  if (!loaded())
    return false;

  db_->Release();

  LOG(INFO) << "closed db '" << name() << "'.";
  loaded_ = false;
  readonly_ = false;
  in_transaction_ = false;
  return true;
}

bool LevelDb::CreateMetadata() {
  return Db::CreateMetadata() && MetaUpdate("/db_type", db_type_);
}

bool LevelDb::MetaFetch(const string& key, string* value) {
  return Fetch(kMetaCharacter + key, value);
}

bool LevelDb::MetaUpdate(const string& key, const string& value) {
  return Update(kMetaCharacter + key, value);
}

bool LevelDb::BeginTransaction() {
  if (!loaded())
    return false;
  db_->ClearBatch();
  in_transaction_ = true;
  ++transaction_id_;
  return true;
}

bool LevelDb::AbortTransaction() {
  if (!loaded() || !in_transaction())
    return false;
  db_->ClearBatch();
  in_transaction_ = false;
  return true;
}

bool LevelDb::CommitTransaction() {
  if (!loaded() || !in_transaction())
    return false;
  bool ok = db_->CommitBatch();
  db_->ClearBatch();
  in_transaction_ = false;
  return ok;
}

template <>
RIME_DLL string UserDbComponent<LevelDb>::extension() const {
  return ".userdb";
}

template <>
RIME_DLL UserDbWrapper<LevelDb>::UserDbWrapper(const path& file_path,
                                               const string& db_name)
    : LevelDb(file_path, db_name, "userdb") {}

template <>
RIME_DLL string UserDbComponent<CachedLevelDb>::extension() const {
  return ".userdb";
}

template <>
RIME_DLL UserDbWrapper<CachedLevelDb>::UserDbWrapper(const path& file_path,
                                                     const string& db_name)
    : CachedLevelDb(file_path, db_name, "userdb") {}

}  // namespace rime
