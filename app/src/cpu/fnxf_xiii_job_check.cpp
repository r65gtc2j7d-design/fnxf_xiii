// perf/exact-cpu (2026-12-30), diagnostic build only (build_switch.py --mem-sim, with fnxf_xiii_diag_job_trace and
// fnxf_xiii_diag_job_check): do the jobs of cpu/fnxf_xiii_job_split.cpp share memory with what would run beside them, and does an
// object's job of cpu/fnxf_xiii_object_chain.cpp need what another object's left?
//
// In every frame the main thread runs all the jobs itself, in turn, as when a frame is recorded.
// A moved job: of the levels it would run beside, and of the effect threads they start, every word touched is kept, and the
// accesses of the job itself, at its own level, are looked up.
// The objects' rows (levels 220, 234, 240, 244): for every word, which objects read and wrote it at which of the four levels. In
// the rows an object's job may come before another object's job of an earlier level: what one of them writes, the other must
// not touch. The physics queries, which the game makes one at a time under a lock, are looked at by value instead: a word one
// query leaves other than it was when the four levels began must be read by no other object's query before it writes it.
// Each new pair of places in conflict is a [job check] line; a summary every 10 s. fnxf_xiii_mem_kinds.bin beside the game
// (tools/mem_kinds.py) says which places write.
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

#include "fnxf_xiii_object_chain.h"
#include "profiler/switch_cpu_profiler.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <switch.h>

REXCVAR_DEFINE_BOOL(fnxf_xiii_diag_job_check, false, "fnxf_xiii",
                    "Diagnostic (--mem-sim build, with fnxf_xiii_diag_job_trace): the jobs of fnxf_xiii_job_split and "
                    "fnxf_xiii_object_chain are checked, every frame, against those that would run beside them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

extern "C" bool g_fnxf_mem_sim;

namespace {

namespace rows = fnxf_object_chain;

constexpr uint32_t kPlaces = 1u << 17, kWords = 1u << 20, kRowWords = 1u << 18;
// the game's lock around its physics queries: +4, +8 how many times taken, +16 by which thread
constexpr uint32_t kLock = 0x82BC0000u + 0xC678u;

struct Place {
  const char *function = nullptr;
  uint32_t line = 0;
  uint8_t store = 0, size = 4;
};
struct Kept {
  uint32_t ea = 0, epoch = 0, read = 0, written = 0;  // the last places + 1
};
enum { kNo, kKeep, kLookUp };
struct Moved {
  const char *name = nullptr;
  uint32_t function = 0, start = 0, level = 0;
  int state = kNo;
  uint32_t epoch = 0;
  uint64_t times = 0;
  Kept words[kWords];
};
struct Row {  // a word of the four levels; objects as number + 1, 255 several
  uint32_t ea = 0, epoch = 0;
  uint32_t first = 0;    // what it was when they began
  uint32_t section = 0;  // the last query that wrote it
  uint8_t wrote[2][4], read[2][4];  // by level; [0] outside the lock, [1] inside: `read` before the query wrote it
  uint8_t left[4];                  // a query of that level ended with the word other than `first`
  uint32_t write_place = 0, read_place = 0;
};
struct Pair {
  uint32_t count = 0, ea = 0;
};
struct Check {
  Place places[kPlaces];
  Moved moved[2];
  Row rows[kRowWords];
  std::vector<uint64_t> kinds;
  std::unordered_map<uint64_t, Pair> pairs;
  std::vector<uint64_t> fresh;
  std::vector<std::pair<uint64_t, uint32_t>> waiting;  // of this frame's rows: only if the frame would run in rows
  std::vector<Row *> written;                          // by the query that runs
  std::vector<uint32_t> objects;
  rows::Chains chains;
};
std::unique_ptr<Check> c;
Mutex g_mutex;
bool g_any = false;
uint8_t *g_base = nullptr;
int g_stage = -1;
uint8_t g_object = 0;
bool g_fit = false, g_held = false;
uint32_t g_epoch = 0, g_section = 0;
uint64_t g_frames = 0, g_looked = 0, g_full = 0, g_conflicts = 0, g_effects = 0, g_next = 0;
uint64_t g_row_frames = 0, g_row_objects = 0, g_row_accesses = 0, g_queries = 0, g_unfit = 0;
void *g_main = nullptr;

uint32_t Now(uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(g_base + ea)); }

uint32_t Hash(const char *s, uint32_t line) {  // tools/mem_kinds.py: the same
  uint32_t h = 2166136261u;
  for (; *s; ++s)
    h = (h ^ uint8_t(*s)) * 16777619u;
  for (int i = 0; i < 4; ++i, line >>= 8)
    h = (h ^ (line & 255)) * 16777619u;
  return h;
}

uint32_t PlaceOf(const char *function, uint32_t line) {
  uint32_t h = uint32_t((uintptr_t(function) >> 3) * 0x9E3779B1u ^ line * 0x85EBCA6Bu);
  h ^= h >> 15;
  for (;; ++h) {
    Place &p = c->places[h & (kPlaces - 1)];
    if (p.function == function && p.line == line)
      return h & (kPlaces - 1);
    if (!p.function) {
      const uint64_t key = uint64_t(Hash(function, line)) << 16;
      const auto at = std::lower_bound(c->kinds.begin(), c->kinds.end(), key);
      if (at != c->kinds.end() && (*at >> 16) == (key >> 16)) {
        p.store = uint8_t((*at >> 8) & 1);
        p.size = uint8_t(*at & 255);
      }
      p.line = line;
      p.function = function;
      return h & (kPlaces - 1);
    }
  }
}

template <typename T>
T *Find(T *table, uint32_t size, uint32_t epoch, uint32_t ea, bool make) {
  uint32_t h = (ea >> 2) * 0x9E3779B1u;
  h ^= h >> 14;
  for (uint32_t i = 0; i < 256; ++i, ++h) {
    T &w = table[h & (size - 1)];
    if (w.epoch != epoch) {
      if (!make)
        return nullptr;
      w = T{};
      w.ea = ea;
      w.epoch = epoch;
      return &w;
    }
    if (w.ea == ea)
      return &w;
  }
  ++g_full;
  return nullptr;
}

enum { kViewPair, kSoundsPair, kRowsPair, kQueriesPair };
const char *const kPairNames[] = {"view", "sounds", "rows", "queries"};

uint64_t Key(uint32_t kept, uint32_t place, uint32_t which) { return uint64_t(kept - 1) << 32 | place << 2 | which; }

void Conflict(uint64_t key, uint32_t ea) {
  ++g_conflicts;
  Pair &p = c->pairs[key];
  if (!p.count++) {
    p.ea = ea;
    c->fresh.push_back(key);
  }
}

bool Other(uint8_t who) { return who && who != g_object; }
void Mark(uint8_t &who) { who = who && who != g_object ? 255 : g_object; }

// The query is over: a word it leaves other than it was at the start is one the other objects' queries must not read.
void EndQuery() {
  for (Row *r : c->written) {
    if (Now(r->ea) == r->first)
      continue;
    for (int t = 0; t < 4; ++t)
      if (t != g_stage && Other(r->read[1][t]))
        c->waiting.push_back({Key(r->write_place, r->read_place - 1, kQueriesPair), r->ea});
    Mark(r->left[g_stage]);
  }
  c->written.clear();
}

void RowAt(uint32_t ea, bool store, uint32_t id) {
  if (ea >= kLock && ea < kLock + 24)
    return;
  ++g_row_accesses;
  Row *r = Find(c->rows, kRowWords, g_epoch, ea, true);
  if (!r)
    return;
  if (!r->write_place && !r->read_place)
    r->first = Now(ea);
  const int in = g_held;
  for (int t = 0; t < g_stage; ++t) {
    // both inside the lock: by value, below
    const bool wrote = Other(r->wrote[0][t]) || (!in && Other(r->wrote[1][t]));
    const bool read = Other(r->read[0][t]) || (!in && Other(r->read[1][t]));
    if (wrote)
      c->waiting.push_back({Key(r->write_place, id, kRowsPair), ea});
    else if (store && read)
      c->waiting.push_back({Key(r->read_place, id, kRowsPair), ea});
  }
  if (store) {
    if (in && r->section != g_section) {
      r->section = g_section;
      c->written.push_back(r);
    }
    Mark(r->wrote[in][g_stage]);
    r->write_place = id + 1;
  } else if (!in || r->section != g_section) {
    if (in)
      for (int t = 0; t < 4; ++t)
        if (t != g_stage && Other(r->left[t]))
          c->waiting.push_back({Key(r->write_place, id, kQueriesPair), ea});
    Mark(r->read[in][g_stage]);
    r->read_place = id + 1;
  }
}

bool EffectThread() {
  static thread_local int is = -1;
  if (is < 0) {
    char name[64] = {};
    is = os::switch_cpu_profiler::TryGetCurrentThreadName(name, sizeof(name)) && std::strstr(name, "vfx") != nullptr;
  }
  return is == 1;
}

}  // namespace

bool FnxfXiiiJobCheck() {
  static const bool on = REXCVAR_GET(fnxf_xiii_diag_job_check);
  return on;
}

// cpu/fnxf_xiii_mem_sim.cpp: every access of the game's code while g_fnxf_mem_sim is on, before it is made.
void FnxfXiiiJobCheckAt(uint32_t ea, const char *function, uint32_t line) {
  if (!g_any || (ea >= 0x70000000u && ea < 0x71000000u))  // the threads' stacks
    return;
  const bool effect = armGetTls() != g_main;
  if (effect && !EffectThread())
    return;
  mutexLock(&g_mutex);
  if (g_any) {
    g_effects += effect;
    if (g_stage >= 0 && !effect) {
      const bool held = Now(kLock + 8) != 0;
      if (g_held && !held)
        EndQuery();
      if (held && !g_held) {
        ++g_section;
        ++g_queries;
      }
      g_held = held;
    }
    const uint32_t id = PlaceOf(function, line);
    const Place &p = c->places[id];
    const uint32_t size = std::max<uint32_t>(p.size, 4), from = ea & (size >= 16 ? ~(size - 1) : ~3u);
    const bool moving = !effect && (c->moved[0].state == kLookUp || c->moved[1].state == kLookUp);
    for (uint32_t w = from; w < from + size; w += 4) {
      for (uint32_t m = 0; m < 2; ++m) {
        Moved &job = c->moved[m];
        if (job.state == kKeep && !moving) {  // (one moved job after the other, as in the game)
          if (Kept *k = Find(job.words, kWords, job.epoch, w, true))
            (p.store ? k->written : k->read) = id + 1;
        } else if (job.state == kLookUp && !effect) {
          ++g_looked;
          if (const Kept *k = Find(job.words, kWords, job.epoch, w, false)) {
            if (k->written)
              Conflict(Key(k->written, id, m), w);
            else if (p.store && k->read)
              Conflict(Key(k->read, id, m), w);
          }
        }
      }
      if (g_stage >= 0 && !effect)
        RowAt(w, p.store, id);
    }
  }
  mutexUnlock(&g_mutex);
}

// cpu/fnxf_xiii_object_chain.cpp, main thread: level 220 is about to be prepared.
void FnxfXiiiJobCheckRows(uint8_t *base, uint32_t lists) {
  if (!c)
    return;
  rows::Refusal refusal;
  g_fit = c->chains.Build(base, lists, &refusal) != 0;
  c->chains.End();
  if (!g_fit) {
    ++g_unfit;
    return;
  }
  ++g_epoch;
  g_held = false;
  c->waiting.clear();
  c->written.clear();
  c->objects.clear();
}

// cpu/fnxf_xiii_job_diag.cpp: the main thread has taken this job (function 0: found none).
void FnxfXiiiJobCheckJob(uint32_t level, uint32_t function, uint32_t object) {
  if (!c)
    return;
  mutexLock(&g_mutex);
  if (g_stage >= 0 && g_held)
    EndQuery();
  g_held = false;
  g_stage = -1;
  g_any = false;
  for (Moved &m : c->moved) {
    if (level == m.level && function == m.function && m.state == kKeep) {
      m.state = kLookUp;
      ++m.times;
    } else if (level >= m.start && level < m.level) {
      if (m.state != kKeep)
        ++m.epoch;
      m.state = kKeep;
    } else {
      m.state = kNo;
    }
    g_any |= m.state != kNo;
  }
  const int stage = rows::Stage(int32_t(level));
  if (g_fit && stage >= 0 && function == rows::kFunction[stage] && object) {
    const uint32_t body = stage == 1 ? Now(object + 4) : object, owner = stage == 0 ? object : body ? Now(body + 160) : 0;
    auto at = std::find(c->objects.begin(), c->objects.end(), owner);
    if (at == c->objects.end() && c->objects.size() < 250) {
      c->objects.push_back(owner);
      at = c->objects.end() - 1;
    }
    if (at != c->objects.end()) {
      g_object = uint8_t(at - c->objects.begin() + 1);
      g_stage = stage;
      g_any = true;
    }
  } else if (g_fit && level > uint32_t(rows::kLevel[rows::kStages - 1])) {
    g_fit = false;
    ++g_row_frames;
    g_row_objects += c->objects.size();
    for (const auto &[key, ea] : c->waiting)
      Conflict(key, ea);
    c->waiting.clear();
  }
  g_fnxf_mem_sim = g_any;
  mutexUnlock(&g_mutex);
}

// The main thread starts a new frame.
void FnxfXiiiJobCheckFrame() {
  if (!c) {
    c = std::make_unique<Check>();
    c->moved[0].name = "view";
    c->moved[0].function = 0x82700000u + 0x2BCD8u;
    c->moved[0].start = 402;
    c->moved[0].level = 450;
    c->moved[1].name = "sounds";
    c->moved[1].function = 0x82700000u + 0x27718u;
    c->moved[1].start = 420;
    c->moved[1].level = 466;
    g_main = armGetTls();
    g_base = rex::system::kernel_state()->memory()->virtual_membase();
    if (std::FILE *f = std::fopen("sdmc:/switch/fnxf_xiii/fnxf_xiii_mem_kinds.bin", "rb")) {
      uint32_t n = 0;
      if (std::fread(&n, 4, 1, f) == 1 && n < 8'000'000) {
        c->kinds.resize(n);
        if (std::fread(c->kinds.data(), 8, n, f) != n)
          c->kinds.clear();
      }
      std::fclose(f);
    }
    REXLOG_INFO("[job check] {} kinds of places{}", c->kinds.size(), c->kinds.empty() ? ": NOTHING CAN BE CHECKED" : "");
  }
  g_fnxf_mem_sim = false;
  mutexLock(&g_mutex);
  g_any = false;
  g_stage = -1;
  g_fit = false;
  for (Moved &m : c->moved)
    m.state = kNo;
  mutexUnlock(&g_mutex);
  ++g_frames;
  for (uint64_t key : c->fresh) {
    const Place &a = c->places[key >> 32], &b = c->places[uint32_t(key) >> 2];
    REXLOG_INFO("[job check] {} {:08X}: {} {} {} then {} {} {}", kPairNames[key & 3], c->pairs[key].ea, a.function, a.line,
                a.store ? "writes" : "reads", b.function, b.line, b.store ? "writes" : "reads");
  }
  c->fresh.clear();
  const uint64_t now = armTicksToNs(armGetSystemTick());
  if (now < g_next)
    return;
  g_next = now + 10'000'000'000ull;
  REXLOG_INFO("[job check] {} frames, view {} times, sounds {} times, rows {} times ({} objects, {} accesses, {} queries; {} "
              "frames not for rows); {} looked up, {} accesses of effect threads, {} not kept; {} conflicts, {} pairs",
              g_frames, c->moved[0].times, c->moved[1].times, g_row_frames, g_row_objects, g_row_accesses, g_queries, g_unfit,
              g_looked, g_effects, g_full, g_conflicts, c->pairs.size());
}
