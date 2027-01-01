/**
 * perf/exact-cpu (2026-12-29, audio_xma_cache): XMA frames already decoded, kept to be handed out again when the same sound
 * is played again (a step, a hit, the interface).
 *
 * What a frame decodes to depends on its bits and on what the frame before left in the decoder (the overlap and its block
 * length: FFmpeg's decode_frame), so on the sound from its start. An entry is therefore found by the entry before it and its
 * own bits, both compared in full: no result rests on a hash. A sound's first frame follows a root, one per rate and
 * channel count.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rex::audio::xma_cache {

struct Counters {
  std::atomic<uint64_t> frames{0}, hits{0}, decode_ns{0}, replays{0}, evicted{0}, checked{0}, differ{0};
};

class Cache {
 public:
  // The entry before a sound's first frame. Entry numbers start above these.
  static uint64_t Root(uint32_t rate, uint32_t channels) { return uint64_t(rate) * 2 + channels - 1; }

  // The entry after 'before' with these bits: its samples into 'pcm', its number returned (0: none).
  uint64_t Find(uint64_t before, const uint8_t* bits, size_t size, uint8_t* pcm, size_t pcm_bytes) {
    const uint64_t key = Hash(before, bits, size);
    std::lock_guard lock(mutex_);
    const auto it = map_.find(key);
    if (it == map_.end())
      return 0;
    const Entry& e = *it->second;
    if (e.before != before || e.size != size || e.pcm_bytes != pcm_bytes || std::memcmp(e.data.get(), bits, size) != 0)
      return 0;
    std::memcpy(pcm, e.data.get() + size, pcm_bytes);
    entries_.splice(entries_.begin(), entries_, it->second);
    return e.id;
  }

  uint64_t Add(uint64_t before, const uint8_t* bits, size_t size, const uint8_t* pcm, size_t pcm_bytes, size_t budget,
               Counters& counters) {
    const uint64_t key = Hash(before, bits, size);
    Entry e;
    e.key = key;
    e.before = before;
    e.size = uint32_t(size);
    e.pcm_bytes = uint32_t(pcm_bytes);
    std::lock_guard lock(mutex_);
    e.data = Take(size + pcm_bytes);
    std::memcpy(e.data.get(), bits, size);
    std::memcpy(e.data.get() + size, pcm, pcm_bytes);
    const uint64_t id = e.id = ++last_id_;
    if (const auto it = map_.find(key); it != map_.end())
      Remove(it->second);  // another frame with the same key, or the same one after a frame that was let go
    bytes_ += Cost(e);
    entries_.push_front(std::move(e));
    map_[key] = entries_.begin();
    while (spare_bytes_ > kSpareMost)
      DropSpare();
    while (bytes_ > budget && entries_.size() > 1) {
      Remove(std::prev(entries_.end()));
      counters.evicted.fetch_add(1, std::memory_order_relaxed);
    }
    return id;
  }

  void Size(size_t& entries, size_t& bytes) {
    std::lock_guard lock(mutex_);
    entries = entries_.size();
    bytes = bytes_;
  }

 private:
  struct Entry {
    uint64_t key = 0, id = 0, before = 0;
    uint32_t size = 0, pcm_bytes = 0;
    std::unique_ptr<uint8_t[]> data;  // the frame's bits, then its samples
  };
  using Iterator = std::list<Entry>::iterator;

  // perf/exact-cpu (2026-12-31): the blocks of the frames let go serve the next ones, by sizes rounded up to kStep, and do not go back to
  // the system's allocator: newlib keeps its free blocks of these sizes sorted in one list and walks it at each malloc and free, longer
  // and longer once the cache is full.
  static constexpr size_t kStep = 256, kClasses = 64, kSpareMost = 2u << 20;
  static size_t Room(size_t bytes) { return (bytes + kStep - 1) / kStep * kStep; }
  std::unique_ptr<uint8_t[]> Take(size_t bytes) {
    const size_t room = Room(bytes), c = room / kStep;
    if (c < kClasses && !spare_[c].empty()) {
      std::unique_ptr<uint8_t[]> block = std::move(spare_[c].back());
      spare_[c].pop_back();
      spare_bytes_ -= room;
      return block;
    }
    return std::make_unique_for_overwrite<uint8_t[]>(room);
  }
  void Keep(std::unique_ptr<uint8_t[]> block, size_t bytes) {
    const size_t room = Room(bytes), c = room / kStep;
    if (c >= kClasses)
      return;
    spare_[c].push_back(std::move(block));
    spare_bytes_ += room;
  }
  void DropSpare() {  // one block of the size that has the most
    size_t most = 0;
    for (size_t c = 1; c < kClasses; ++c)
      if (spare_[c].size() * c > spare_[most].size() * most)
        most = c;
    spare_[most].pop_back();
    spare_bytes_ -= most * kStep;
  }

  static size_t Cost(const Entry& e) { return Room(e.size + e.pcm_bytes) + sizeof(Entry) + 64; }
  void Remove(Iterator it) {
    bytes_ -= Cost(*it);
    Keep(std::move(it->data), size_t(it->size) + it->pcm_bytes);
    map_.erase(it->key);
    entries_.erase(it);
  }

  static uint64_t Hash(uint64_t before, const uint8_t* p, size_t size) {
    uint64_t h = before * 0x9E3779B97F4A7C15ull ^ size;
    for (; size >= 8; p += 8, size -= 8) {
      uint64_t v;
      std::memcpy(&v, p, 8);
      h = (h ^ v) * 0xFF51AFD7ED558CCDull;
      h ^= h >> 32;
    }
    uint64_t v = 0;
    std::memcpy(&v, p, size);
    h = (h ^ v) * 0xC4CEB9FE1A85EC53ull;
    return h ^ (h >> 29);
  }

  std::mutex mutex_;
  std::list<Entry> entries_;  // the last used first
  std::unordered_map<uint64_t, Iterator> map_;
  size_t bytes_ = 0, spare_bytes_ = 0;
  std::vector<std::unique_ptr<uint8_t[]>> spare_[kClasses];
  uint64_t last_id_ = 1u << 20;
};

}  // namespace rex::audio::xma_cache
