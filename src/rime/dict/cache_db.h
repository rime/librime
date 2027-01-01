//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_CACHE_DB_H_
#define RIME_CACHE_DB_H_

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include <boost/intrusive/list.hpp>

#include <rime/algo/cooldown.h>
#include <rime/common.h>
#include <rime/dict/db.h>

namespace rime {

// A Db with a write-through, lazily populated, evictable in-memory cache of
// its records.
//
// - Accessors read from memory. Key ranges are loaded from BaseDb in chunks
//   the first time an accessor reaches them. Fetch() reads a loaded chunk, or
//   else BaseDb, without loading anything.
//
// - Every write goes to BaseDb first. The cache follows only a write that
//   succeeded, so a failed write never makes it disagree with BaseDb.
//
// - Writes made in a transaction are visible to reads right away, unlike
//   with LevelDb, so that a transaction can build on its own writes. If the
//   transaction is aborted or its commit fails, the cache goes back to
//   BaseDb's committed records.
//
// - Open(), Close() and Restore() clear the cache.
//
// - Unlike LevelDb's accessors, which read a snapshot of the db taken when
//   they are created, ours read the live cache. They see writes made while
//   they are in use: records erased ahead of them are skipped, and records
//   inserted ahead of them are visited. Avoid writing to the db while
//   iterating over it.
//
// - An accessor keeps working after writes and after Close()/Open(): it
//   carries on from the first record at or after its current key. Once
//   the db is destroyed, the accessor is permanently exhausted.
//
// - After a range can't be read, no other is read from BaseDb until a
//   delay has passed. This is because Seek can have high overheads
//   and CacheDb can Seek many times. Meanwhile accessors outside the
//   loaded ranges report failure.  Open(), Close() and Restore() end
//   the delay.
//
// Not thread-safe; like the underlying Db, an instance is used from one thread
// at a time.
template <class BaseDb>
class CacheDb : public BaseDb {
 public:
  static constexpr size_t kChunkRecords = 256;
  // The budget of a new db. A fully loaded user db with ~130k records takes
  // ~8MB; typing touches a small fraction of it.
  static constexpr size_t kDefaultBudget = 4u << 20;
  // How long to wait after a failed load before trying to load again.
  static constexpr std::chrono::milliseconds kDefaultRetryDelay{1000};

  using BaseDb::BaseDb;
  ~CacheDb() override {
    lifetime_.reset();
    ClearCache();
  }

  // Opening a db that is already open fails, and changes nothing.
  bool Open() override {
    if (!this->loaded())
      Reset();
    return BaseDb::Open();
  }
  bool OpenReadOnly() override {
    if (!this->loaded())
      Reset();
    return BaseDb::OpenReadOnly();
  }
  // An open transaction is lost on close.
  bool Close() override {
    Reset();
    return BaseDb::Close();
  }
  bool Restore(const path& snapshot_file) override {
    bool ok = BaseDb::Restore(snapshot_file);
    ClearCache();
    load_cooldown_.Cancel();
    return ok;
  }

  an<DbAccessor> Query(const string& key) override {
    if (!this->loaded())
      return nullptr;
    return New<Accessor>(this, key);
  }

  bool Fetch(const string& key, string* value) override {
    if (!value || !this->loaded())
      return false;
    if (Chunk* chunk = FindChunk(key)) {
      Touch(chunk);
      size_t i = chunk->Find(key);
      if (i == chunk->entries.size())
        return false;
      value->assign(chunk->value(i));
      return true;
    }
    // not cached: a point read, after the open transaction's own write
    if (const auto* pending = FindPending(key)) {
      if (*pending)
        *value = **pending;
      return pending->has_value();
    }
    return BaseDb::Fetch(key, value);
  }

  bool Update(const string& key, const string& value) override {
    if (!BaseDb::Update(key, value))
      return false;
    OnWrite(key, value);
    return true;
  }
  bool Erase(const string& key) override {
    if (!BaseDb::Erase(key))
      return false;
    OnWrite(key, std::nullopt);
    return true;
  }

  bool BeginTransaction() override {
    // a transaction still open is dropped
    DropPending();
    return BaseDb::BeginTransaction();
  }
  bool AbortTransaction() override {
    bool ok = BaseDb::AbortTransaction();
    DropPending();
    return ok;
  }
  bool CommitTransaction() override {
    bool ok = BaseDb::CommitTransaction();
    if (ok)
      pending_.clear();
    else
      DropPending();
    EvictUntilFits();
    return ok;
  }

  // The most memory the cache takes, but for chunks accessors are on.
  size_t budget() const { return budget_; }
  void set_budget(size_t bytes) {
    budget_ = bytes;
    EvictUntilFits();
  }

  void set_retry_delay(std::chrono::milliseconds delay) {
    load_cooldown_.set_duration(delay);
  }

  // Introspection, for tests and diagnostics.
  size_t chunk_count() const { return chunks_.size(); }
  size_t cached_bytes() const { return bytes_; }
  size_t chunk_loads() const { return chunk_loads_; }

 private:
  // How the cache stays correct
  //
  // chunks_ holds loaded key ranges, sorted by lo and never overlapping. There
  // may be gaps between them: ranges never loaded, or evicted. A key in a gap
  // is simply not cached.
  //
  // Each chunk holds exactly the records BaseDb holds in its range, with the
  // same values, as of the writes made so far, committed or in the open
  // transaction. This is what lets reads skip BaseDb. It holds because:
  // - Load() copies the whole range from BaseDb, then applies the open
  //   transaction's writes in the range;
  // - every write to BaseDb is applied to the chunk covering its key, right
  //   after the write;
  // - when BaseDb drops the open transaction (abort, failed commit, a new
  //   transaction, close), every chunk holding one of its writes is dropped;
  // - anything else that changes BaseDb wholesale (Open, Close, Restore)
  //   drops all chunks.
  //
  // Load() makes chunks of at most kChunkRecords records, counting the open
  // transaction's writes. Writes add records, so a chunk is split in two once
  // it holds twice that.
  //
  // Chunks are evicted in LRU order when the db exceeds its budget. Each db
  // has its own budget, so an idle db never crowds out a busy one, and
  // eviction never reaches across dbs or threads. Chunks newly loaded by
  // an accessor moving past a chunk boundary go to the cold end of the LRU, so
  // long scans don't evict hot chunks; they move to the front only if used
  // again. A chunk with an accessor on it is pinned and never evicted, so the
  // accessor's pointer to it stays valid; chunks over budget are evicted once
  // the accessor is gone.

  // A record of a chunk: where its key and value are in the chunk's arena.
  struct Entry {
    uint32_t key_offset;
    uint32_t key_length;
    uint32_t value_offset;
    uint32_t value_length;
  };

  // The records of one key range [lo, hi), held in memory.
  struct Chunk : boost::intrusive::list_base_hook<> {
    string lo;
    std::optional<string> hi;  // exclusive; none: up to the end of the db
    // Key and value bytes of the entries. A write appends new bytes and
    // leaves the old ones as garbage until Compact(); 32-bit offsets are
    // enough because Compact() keeps the arena within a few times the
    // chunk's data.
    string arena;
    size_t garbage = 0;     // arena bytes no longer referenced
    vector<Entry> entries;  // sorted by key, with unique keys
    // Incremented on every change, so that accessors notice and re-seek.
    size_t version = 0;
    size_t accounted_bytes = 0;  // as last added to bytes_
    int pins = 0;                // accessors on this chunk
    // Dropped from the cache while pinned; freed when the last accessor
    // leaves it.
    bool dropped = false;

    explicit Chunk(string start) : lo(std::move(start)) {}

    std::string_view key(size_t i) const {
      return slice(entries[i].key_offset, entries[i].key_length);
    }
    std::string_view value(size_t i) const {
      return slice(entries[i].value_offset, entries[i].value_length);
    }
    bool Contains(std::string_view k) const {
      return std::string_view(lo) <= k && (!hi || k < *hi);
    }
    // The index of the first entry whose key is >= k.
    size_t LowerBound(std::string_view k) const {
      auto it = std::lower_bound(entries.begin(), entries.end(), k,
                                 [this](const Entry& e, std::string_view x) {
                                   return slice(e.key_offset, e.key_length) < x;
                                 });
      return static_cast<size_t>(it - entries.begin());
    }
    // The index of the entry of key k, or entries.size() if none.
    size_t Find(std::string_view k) const {
      size_t i = LowerBound(k);
      return i < entries.size() && key(i) == k ? i : entries.size();
    }

    // Appends a record after the last one, while loading.
    void Append(std::string_view k, std::string_view v) {
      entries.push_back(Store(k, v));
    }
    void Put(std::string_view k, std::string_view v) {
      ++version;
      size_t i = LowerBound(k);
      if (i < entries.size() && key(i) == k) {
        garbage += entries[i].value_length;
        entries[i].value_offset = static_cast<uint32_t>(arena.size());
        entries[i].value_length = static_cast<uint32_t>(v.size());
        arena.append(v);
      } else {
        entries.insert(entries.begin() + i, Store(k, v));
      }
      CompactIfNeeded();
    }
    void Erase(std::string_view k) {
      ++version;
      size_t i = Find(k);
      if (i == entries.size())
        return;
      garbage += entries[i].key_length + entries[i].value_length;
      entries.erase(entries.begin() + i);
      CompactIfNeeded();
    }

    // The memory the chunk takes now.
    size_t Bytes() const {
      return sizeof(Chunk) + lo.capacity() + (hi ? hi->capacity() : 0) +
             arena.capacity() + entries.capacity() * sizeof(Entry);
    }

    // Moves the records from index i on into a new chunk, and returns it.
    the<Chunk> SplitAt(size_t i) {
      auto upper = std::make_unique<Chunk>(string(key(i)));
      upper->hi = hi;
      for (size_t j = i; j < entries.size(); ++j)
        upper->Append(key(j), value(j));
      hi = upper->lo;
      entries.resize(i);
      ++version;
      Compact();
      return upper;
    }

   private:
    std::string_view slice(uint32_t offset, uint32_t length) const {
      return std::string_view(arena.data() + offset, length);
    }
    // Stores a record's bytes at the end of the arena.
    Entry Store(std::string_view k, std::string_view v) {
      Entry e{static_cast<uint32_t>(arena.size()),
              static_cast<uint32_t>(k.size()),
              static_cast<uint32_t>(arena.size() + k.size()),
              static_cast<uint32_t>(v.size())};
      arena.append(k);
      arena.append(v);
      return e;
    }
    // Compacts once garbage takes up half the arena.
    void CompactIfNeeded() {
      if (garbage > std::max<size_t>(4096, arena.size() / 2))
        Compact();
    }
    // Rewrites the arena without garbage.
    void Compact() {
      string compacted;
      compacted.reserve(arena.size() - garbage);
      for (Entry& e : entries) {
        uint32_t key_offset = static_cast<uint32_t>(compacted.size());
        compacted.append(slice(e.key_offset, e.key_length));
        uint32_t value_offset = static_cast<uint32_t>(compacted.size());
        compacted.append(slice(e.value_offset, e.value_length));
        e.key_offset = key_offset;
        e.value_offset = value_offset;
      }
      arena.swap(compacted);
      arena.shrink_to_fit();
      garbage = 0;
    }
  };

  struct PendingWrite {
    string key;
    std::optional<string> value;  // none: erased
  };

  // Iterates records in key order, loading chunks as needed, as LevelDb's
  // accessors do.
  //
  // While on a record, the accessor pins the chunk it is in, and remembers
  // the record's key along with the cache's generation and the chunk's
  // version. If the cache was cleared or the chunk changed since, its position
  // may be stale, so it re-seeks to the first record at or after that key. If
  // a chunk can't be loaded, as while the db is closed, it waits at that key
  // and tries again next time.
  // Accessors can outlive the db. Close/Open only changes the cache
  // generation, so keep the same lifetime token across reopens.
  struct Lifetime {};

  class Accessor : public DbAccessor {
   public:
    Accessor(CacheDb* db, const string& prefix)
        : DbAccessor(prefix),
          db_(db),
          lifetime_(db->lifetime_),
          metadata_(prefix == "\x01") {
      Accessor::Reset();
    }
    ~Accessor() override {
      if (lifetime_.expired())
        return;
      Unpin();
      // reclaim what pinned chunks kept over budget
      db_->EvictUntilFits();
    }

    // As with LevelDbAccessor, these succeed even if no record follows;
    // GetNextRecord() and exhausted() then report the end.
    bool Reset() override {
      if (lifetime_.expired())
        return false;
      Seek(prefix_);
      return db_->loaded();
    }
    bool Jump(const string& key) override {
      if (lifetime_.expired())
        return false;
      Seek(key);
      return db_->loaded();
    }

    // As with LevelDbAccessor, the key of the first record past the prefix is
    // returned, though the call fails.
    bool GetNextRecord(string* key, string* value) override {
      if (!key || !value || !Valid())
        return false;
      *key = key_;
      if (!Matches(key_))
        return false;
      if (metadata_)
        key->erase(0, 1);  // metadata keys come without the meta character
      value->assign(chunk_->value(index_));
      ++index_;
      Settle();
      return true;
    }

    bool exhausted() override { return !Valid() || !Matches(key_); }

    // Whether a range could not be read, the db being open.
    bool failed() override { return !lifetime_.expired() && failed_; }

   private:
    bool Matches(std::string_view key) const {
      return key.size() >= prefix_.size() &&
             key.compare(0, prefix_.size(), prefix_) == 0;
    }

    void Pin(Chunk* chunk) {
      chunk_ = chunk;
      generation_ = db_->generation_;
      ++chunk->pins;
    }
    void Unpin() {
      // chunks of an older generation are gone
      if (chunk_ && generation_ == db_->generation_ && --chunk_->pins == 0 &&
          chunk_->dropped)
        db_->Free(chunk_);
      chunk_ = nullptr;
    }

    // Moves to the first record whose key is >= key.
    void Seek(std::string_view key) {
      string k(key);  // key may refer to key_
      Unpin();
      Chunk* chunk = db_->FindChunk(k);
      if (chunk)
        db_->Touch(chunk);
      else
        chunk = db_->Load(k, false);
      retry_ = !chunk;
      failed_ = !chunk && db_->loaded();
      if (!chunk) {
        key_ = std::move(k);
        return;
      }
      Pin(chunk);
      index_ = chunk->LowerBound(k);
      Settle();
    }

    // Whether the accessor is on a record, after re-seeking if its position
    // may be stale.
    bool Valid() {
      if (lifetime_.expired())
        return false;
      if (chunk_
              ? generation_ != db_->generation_ || version_ != chunk_->version
              : retry_)
        Seek(key_);
      return chunk_ != nullptr;
    }

    // Moves on to the following chunks until on a record, or at the end.
    void Settle() {
      while (chunk_) {
        if (index_ < chunk_->entries.size()) {
          key_.assign(chunk_->key(index_));
          version_ = chunk_->version;
          return;
        }
        if (!chunk_->hi) {
          Unpin();
          return;
        }
        string hi = *chunk_->hi;
        Chunk* next = db_->FindChunk(hi);
        if (next)
          db_->Touch(next);
        else
          next = db_->Load(hi, true);  // chunk_ is pinned, never evicted here
        Unpin();
        if (!next) {
          retry_ = true;
          failed_ = db_->loaded();
          key_ = std::move(hi);
          return;
        }
        Pin(next);
        index_ = next->LowerBound(hi);
      }
    }

    CacheDb* db_;
    weak<Lifetime> lifetime_;
    bool metadata_;           // a query of all metadata
    Chunk* chunk_ = nullptr;  // pinned; nullptr when not on a record
    size_t generation_ = 0;   // cache generation when chunk_ was pinned
    size_t version_ = 0;      // chunk version at the current record
    size_t index_ = 0;        // the current entry in chunk_
    bool retry_ = false;      // a load failed; seek to key_ again
    bool failed_ = false;     // the load failed with the db open
    string key_;              // the current key, or where to seek again
  };

  static bool KeyLessLo(std::string_view key, const the<Chunk>& chunk) {
    return key < std::string_view(chunk->lo);
  }

  Chunk* FindChunk(std::string_view key) {
    auto it = std::upper_bound(chunks_.begin(), chunks_.end(), key, KeyLessLo);
    if (it == chunks_.begin())
      return nullptr;
    --it;
    return (*it)->Contains(key) ? it->get() : nullptr;
  }

  // Loads the readable range from key on, or returns nullptr on initial error,
  // or while waiting to retry after one.
  //
  // The chunk ends where the next loaded chunk begins, so ranges never
  // overlap, or before the first record that doesn't fit, so it holds at most
  // kChunkRecords records. With no next chunk and fewer records left, it
  // extends to the end of the db.
  //
  // scan: the chunk is reached by an accessor moving past a chunk boundary,
  // rather than by a seek.
  Chunk* Load(std::string_view key, bool scan) {
    if (load_cooldown_.active())
      return nullptr;
    auto accessor = this->loaded() ? BaseDb::Query("") : nullptr;
    if (!accessor)
      return nullptr;
    auto chunk = std::make_unique<Chunk>(string(key));
    auto next =
        std::upper_bound(chunks_.begin(), chunks_.end(), key, KeyLessLo);
    if (next != chunks_.end())
      chunk->hi = (*next)->lo;
    accessor->Jump(chunk->lo);
    string k;
    string v;
    while (!accessor->failed() && accessor->GetNextRecord(&k, &v)) {
      if (chunk->hi && k >= *chunk->hi)
        break;
      if (chunk->entries.size() == kChunkRecords) {
        chunk->hi = k;
        break;
      }
      chunk->Append(k, v);
    }
    if (accessor->failed()) {
      load_cooldown_.Start();
      LOG(ERROR) << "error reading db '" << this->name() << "'";
      if (chunk->entries.empty())
        return nullptr;
      // The next byte string after the last good key starts the unread range.
      chunk->hi = string(chunk->key(chunk->entries.size() - 1)) + '\0';
    }
    for (const auto& w : pending_) {
      if (!chunk->Contains(w.key))
        continue;
      if (w.value)
        chunk->Put(w.key, *w.value);
      else
        chunk->Erase(w.key);
    }
    chunk->arena.shrink_to_fit();
    chunk->entries.shrink_to_fit();
    ++chunk_loads_;
    Chunk* c = chunk.get();
    // replayed writes may have made it too large: cut off pieces from the end
    while (c->entries.size() > kChunkRecords) {
      size_t at = (c->entries.size() - 1) / kChunkRecords * kChunkRecords;
      Account(Insert(c->SplitAt(at), scan));
    }
    Account(c);
    // The new chunk isn't in chunks_ yet, so this can't evict it. If it evicts
    // the next chunk, the new one keeps its end: a gap follows.
    EvictUntilFits();
    return Insert(std::move(chunk), scan);
  }

  // Adds a chunk to the index and the LRU: at the cold end for scan.
  Chunk* Insert(the<Chunk> chunk, bool scan) {
    Chunk* c = chunk.get();
    auto pos = std::upper_bound(chunks_.begin(), chunks_.end(),
                                std::string_view(c->lo), KeyLessLo);
    chunks_.insert(pos, std::move(chunk));
    if (scan)
      lru_.push_back(*c);
    else
      lru_.push_front(*c);
    return c;
  }

  // A write BaseDb accepted; no value erases the key.
  void OnWrite(const string& key, std::optional<std::string_view> value) {
    if (this->in_transaction())
      pending_.push_back(
          {key, value ? std::optional<string>(*value) : std::nullopt});
    Apply(key, value);
  }

  // Applies a write to the chunk covering the key, if any. A key in no chunk
  // needs nothing: no chunk claims to hold it.
  void Apply(const string& key, std::optional<std::string_view> value) {
    Chunk* chunk = FindChunk(key);
    if (!chunk)
      return;
    if (value)
      chunk->Put(key, *value);
    else
      chunk->Erase(key);
    if (chunk->entries.size() > 2 * kChunkRecords)
      Split(chunk);
    Account(chunk);
    EvictUntilFits();
  }

  // The open transaction's latest write of key, if any.
  const std::optional<string>* FindPending(const string& key) const {
    for (auto w = pending_.rbegin(); w != pending_.rend(); ++w) {
      if (w->key == key)
        return &w->value;
    }
    return nullptr;
  }

  // After BaseDb dropped the open transaction, drops every chunk holding one
  // of its writes, to be loaded again when needed.
  void DropPending() {
    for (const auto& w : pending_) {
      if (Chunk* chunk = FindChunk(w.key))
        Drop(chunk);
    }
    pending_.clear();
  }

  void Split(Chunk* chunk) {
    the<Chunk> upper = chunk->SplitAt(chunk->entries.size() / 2);
    Chunk* u = upper.get();
    auto pos = std::upper_bound(chunks_.begin(), chunks_.end(),
                                std::string_view(u->lo), KeyLessLo);
    chunks_.insert(pos, std::move(upper));
    lru_.insert(lru_.iterator_to(*chunk), *u);
    Account(u);
  }

  void Touch(Chunk* chunk) {
    lru_.erase(lru_.iterator_to(*chunk));
    lru_.push_front(*chunk);
  }

  void Account(Chunk* chunk) {
    Unaccount(chunk);
    chunk->accounted_bytes = chunk->Bytes();
    bytes_ += chunk->accounted_bytes;
  }

  void Unaccount(Chunk* chunk) {
    bytes_ -= chunk->accounted_bytes;
    chunk->accounted_bytes = 0;
  }

  // Evicts least recently used chunks, skipping pinned ones, until the cache
  // fits in its budget or nothing more can be evicted. Runs after every load
  // and write, and when an accessor goes.
  void EvictUntilFits() {
    while (bytes_ > budget_) {
      auto victim = std::find_if(lru_.rbegin(), lru_.rend(),
                                 [](const Chunk& c) { return c.pins == 0; });
      if (victim == lru_.rend())
        return;
      Drop(&*victim);
    }
  }

  // Removes a chunk from the cache. A pinned chunk is kept for the accessors
  // on it until they leave; they see its version change and re-seek.
  void Drop(Chunk* chunk) {
    lru_.erase(lru_.iterator_to(*chunk));
    ++chunk->version;
    auto it = std::upper_bound(chunks_.begin(), chunks_.end(),
                               std::string_view(chunk->lo), KeyLessLo) -
              1;
    if (chunk->pins > 0) {
      chunk->dropped = true;
      dropped_.push_back(std::move(*it));
    } else {
      Unaccount(chunk);
    }
    chunks_.erase(it);  // destroys chunk, unless kept
  }

  // Frees a dropped chunk no accessor is on any more.
  void Free(Chunk* chunk) {
    Unaccount(chunk);
    dropped_.erase(std::find_if(
        dropped_.begin(), dropped_.end(),
        [chunk](const the<Chunk>& c) { return c.get() == chunk; }));
  }

  // Drops all chunks and the open transaction's writes, and allows loading at
  // once.
  void Reset() {
    ClearCache();
    pending_.clear();
    load_cooldown_.Cancel();
  }

  // Drops all chunks, but keeps the open transaction's writes, to apply to
  // chunks loaded later.
  void ClearCache() {
    if (chunk_loads_ > 0) {
      LOG(INFO) << "cached db '" << this->name() << "': " << chunks_.size()
                << " chunks, " << bytes_ << " bytes cached; " << chunk_loads_
                << " chunks loaded.";
    }
    ++generation_;  // invalidates accessors' chunk pointers
    chunk_loads_ = 0;
    bytes_ = 0;
    lru_.clear();
    chunks_.clear();
    dropped_.clear();
  }

  an<Lifetime> lifetime_ = New<Lifetime>();
  vector<the<Chunk>> chunks_;          // sorted by lo
  vector<the<Chunk>> dropped_;         // dropped while accessors are on them
  boost::intrusive::list<Chunk> lru_;  // front: most recently used
  vector<PendingWrite> pending_;       // the open transaction's writes
  size_t bytes_ = 0;                   // sum of chunks' accounted bytes
  size_t budget_ = kDefaultBudget;
  size_t chunk_loads_ = 0;
  size_t generation_ = 0;  // incremented whenever all chunks are dropped
  Cooldown load_cooldown_{kDefaultRetryDelay};  // since a failed load
};

}  // namespace rime

#endif  // RIME_CACHE_DB_H_
