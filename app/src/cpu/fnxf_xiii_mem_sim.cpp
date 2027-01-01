// perf/exact-cpu (2026-12-29), diagnostic build only (build_switch.py --mem-sim, with fnxf_xiii_diag_job_trace): which of
// the main thread's accesses to the game's memory miss the caches, and which of those the frame before foretells.
//
// Five frames in a row are recorded every 20 s: the first two fill the model (32 KB 2-way, then 1 MB 16-way: the four
// cores share 2 MB; lines of 64 bytes, least recently used out) and the lists, the next three count. For every access
// that misses both, its line is looked for (a) in the same place's list of the frame before, and of the one before that,
// at the same position give or take 8 (what a prefetch from that list would have fetched), (b) anywhere in either list.
// [memsim] lines: totals, then the places, most misses first (function, line of the generated file).
// The first four recordings of a fight also write their last frame whole, in order, to fnxf_xiii_mem_trace_N.bin beside the
// game (places, then place and address of every access, then the jobs): tools/mem_trace.py reads them. While a frame is
// recorded the job workers find no shared job (cpu/fnxf_xiii_job_diag.cpp), so that the main thread runs them all, in turn.
#include <rex/logging.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <switch.h>

extern "C" {
bool g_fnxf_mem_sim = false;

// tools/stack_pointer.py (REX_STACK_POINTER_CHECK, this build only): a function the pass takes to give r1 back did not.
void FnxfXiiiStackPointerLost(const char *function, uint64_t sp, uint64_t r1) {
  static std::atomic<uint32_t> times{0};
  if (times.fetch_add(1, std::memory_order_relaxed) < 50)
    REXLOG_ERROR("[stack pointer] lost after a call in {}: {:08X}, kept {:08X}", function, r1, sp);
}
}

namespace {

constexpr uint32_t kSites = 1u << 16;
constexpr uint32_t kListMax = 6u << 20;  // accesses kept a frame

struct Site {
  const char *function = nullptr;
  uint32_t line = 0;
  uint32_t seen = 0;                                          // in this frame
  uint32_t accesses = 0, l1 = 0, l2 = 0;                      // missed the first level, both
  uint32_t near1 = 0, near2 = 0, any = 0;                     // of l2: foretold
  uint32_t first[2] = {}, count[2] = {};                      // its part of the two lists before
};

struct Sim {
  Site sites[kSites];
  uint32_t used = 0, lost = 0;
  uint32_t l1[256][2];
  uint32_t l2[1024][16];
  std::vector<uint32_t> site_of, line_of;  // this frame, in order
  std::vector<uint32_t> ea_of;             // the last frame's, whole addresses
  std::vector<uint32_t> jobs;              // the last frame's: access it starts at, level, list, thunk, function, object
  std::vector<uint32_t> list[2];           // the frames before, by place: [0] the last one
  uint64_t accesses = 0, m1 = 0, m2 = 0;
  uint64_t near1 = 0, near2 = 0, any = 0;
};
std::unique_ptr<Sim> g;
void *g_thread = nullptr;
int g_frame = -1;  // of the recording; -1 none
uint64_t g_next = 0;

template <size_t N>
bool Touch(uint32_t (&set)[N], uint32_t line) {  // most recent first
  if (set[0] == line)
    return true;
  size_t i = 1;
  while (i < N && set[i] != line)
    ++i;
  const bool hit = i < N;
  std::memmove(set + 1, set, sizeof(uint32_t) * (hit ? i : N - 1));
  set[0] = line;
  return hit;
}

uint32_t SiteOf(const char *function, uint32_t line) {
  uint32_t h = uint32_t((uintptr_t(function) >> 3) * 0x9E3779B1u ^ line * 0x85EBCA6Bu);
  h ^= h >> 15;
  for (uint32_t i = 0; i < 64; ++i, ++h) {
    Site &s = g->sites[h & (kSites - 1)];
    if (s.function == function && s.line == line)
      return h & (kSites - 1);
    if (!s.function) {
      s.function = function;
      s.line = line;
      ++g->used;
      return h & (kSites - 1);
    }
  }
  ++g->lost;
  return kSites;
}

bool Near(const Site &s, int which, uint32_t at, uint32_t line) {
  const uint32_t *p = g->list[which].data() + s.first[which];
  const uint32_t from = at > 8 ? at - 8 : 0, to = std::min(s.count[which], at + 9);
  for (uint32_t i = from; i < to; ++i)
    if (p[i] == line)
      return true;
  return false;
}
bool Any(const Site &s, int which, uint32_t line) {
  const uint32_t *p = g->list[which].data() + s.first[which];
  for (uint32_t i = 0; i < std::min(s.count[which], 4096u); ++i)
    if (p[i] == line)
      return true;
  return false;
}

// This frame's accesses by place, as the newest list; the newest becomes the older one.
void EndFrame() {
  std::swap(g->list[0], g->list[1]);
  uint32_t at = 0;
  for (Site &s : g->sites) {
    s.first[1] = s.first[0];
    s.count[1] = s.count[0];
    s.first[0] = at;
    s.count[0] = 0;
    at += s.seen;
    s.seen = 0;
  }
  g->list[0].resize(at);
  for (size_t i = 0; i < g->site_of.size(); ++i) {
    Site &s = g->sites[g->site_of[i]];
    g->list[0][s.first[0] + s.count[0]++] = g->line_of[i];
  }
  g->site_of.clear();
  g->line_of.clear();
}

void Report() {
  std::vector<const Site *> all;
  for (const Site &s : g->sites)
    if (s.l2)
      all.push_back(&s);
  std::sort(all.begin(), all.end(), [](const Site *a, const Site *b) { return a->l2 > b->l2; });
  REXLOG_INFO("[memsim] 3 frames: {} accesses, {} miss 32 KB, {} miss 1 MB too; foretold by the frame before {} (same "
              "position), by the one before it {} more, elsewhere in either {} more; {} places, {} not kept",
              g->accesses, g->m1, g->m2, g->near1, g->near2, g->any, g->used, g->lost);
  for (size_t i = 0; i < std::min<size_t>(all.size(), 2500); ++i) {
    const Site &s = *all[i];
    REXLOG_INFO("[memsim] {} {} {} {} {} {} {} {}", s.function, s.line, s.accesses, s.l1, s.l2, s.near1, s.near2, s.any);
  }
}

void Dump() {
  static int files = 0;
  if (files == 4 || g->m2 < 30000 || g->accesses > 6'000'000)  // a fight, not a menu or a loading screen
    return;
  char name[96];
  std::snprintf(name, sizeof(name), "sdmc:/switch/fnxf_xiii/fnxf_xiii_mem_trace_%d.bin", ++files);
  std::FILE *f = std::fopen(name, "wb");
  if (!f)
    return;
  uint32_t places = 0;
  for (const Site &s : g->sites)
    places += s.function != nullptr;
  const uint32_t head[2] = {places, uint32_t(g->site_of.size())};
  std::fwrite(head, 4, 2, f);
  for (uint32_t i = 0; i < kSites; ++i)
    if (const Site &s = g->sites[i]; s.function)
      std::fprintf(f, "%u %s %u\n", i, s.function, s.line);
  std::fwrite(g->site_of.data(), 4, g->site_of.size(), f);
  std::fwrite(g->ea_of.data(), 4, g->ea_of.size(), f);
  const uint32_t jobs = uint32_t(g->jobs.size() / 6);
  std::fwrite(&jobs, 4, 1, f);
  std::fwrite(g->jobs.data(), 4, g->jobs.size(), f);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  REXLOG_INFO("[memsim] {}: {} places, {} accesses{}", name, places, g->site_of.size(), ok ? "" : ", NOT WHOLE");
}

}  // namespace

bool FnxfXiiiJobCheck();  // cpu/fnxf_xiii_job_check.cpp
void FnxfXiiiJobCheckAt(uint32_t ea, const char *function, uint32_t line);
void FnxfXiiiJobCheckJob(uint32_t level, uint32_t function, uint32_t object);
void FnxfXiiiJobCheckFrame();
static bool g_check = false;

extern "C" [[gnu::noinline]] void FnxfMemSimAt(uint32_t ea, const char *function, uint32_t line) {
  if (g_check) {
    FnxfXiiiJobCheckAt(ea, function, line);
    return;
  }
  if (armGetTls() != g_thread)
    return;
  const uint32_t id = SiteOf(function, line);
  if (id == kSites || g->site_of.size() >= kListMax)
    return;
  const uint32_t cache_line = ea >> 6;
  Site &s = g->sites[id];
  const uint32_t at = s.seen++;
  g->site_of.push_back(id);
  g->line_of.push_back(cache_line);
  if (g_frame == 4)
    g->ea_of.push_back(ea);
  const bool hit1 = Touch(g->l1[cache_line & 255], cache_line);
  const bool hit2 = hit1 || Touch(g->l2[cache_line & 1023], cache_line);
  if (g_frame < 2)
    return;
  ++s.accesses;
  ++g->accesses;
  if (hit1)
    return;
  ++s.l1;
  ++g->m1;
  if (hit2)
    return;
  ++s.l2;
  ++g->m2;
  if (Near(s, 0, at, cache_line))
    ++s.near1, ++g->near1;
  else if (Near(s, 1, at, cache_line))
    ++s.near2, ++g->near2;
  else if (Any(s, 0, cache_line) || Any(s, 1, cache_line))
    ++s.any, ++g->any;
}

// cpu/fnxf_xiii_job_diag.cpp: a frame is being recorded; the main thread has taken this job (function 0: found none).
bool FnxfXiiiMemSimOn() { return g_fnxf_mem_sim; }
void FnxfXiiiMemSimJob(uint32_t level, uint32_t list, uint32_t thunk, uint32_t function, uint32_t object, uint32_t owner) {
  if (g_check)
    FnxfXiiiJobCheckJob(level, object, owner);
  else if (g_fnxf_mem_sim && g_frame == 4)
    g->jobs.insert(g->jobs.end(), {uint32_t(g->site_of.size()), level, list, thunk, function, object});
}

// cpu/fnxf_xiii_job_diag.cpp: the main thread starts a new frame.
void FnxfXiiiMemSimFrame() {
  if (FnxfXiiiJobCheck()) {
    g_check = true;
    FnxfXiiiJobCheckFrame();
    return;
  }
  const uint64_t now = armTicksToNs(armGetSystemTick());
  if (g_frame < 0) {
    if (now < g_next)
      return;
    g = std::make_unique<Sim>();
    std::memset(g->l1, 0xFF, sizeof(g->l1));
    std::memset(g->l2, 0xFF, sizeof(g->l2));
    g->site_of.reserve(kListMax);
    g->line_of.reserve(kListMax);
    g->ea_of.reserve(kListMax);
    g_thread = armGetTls();
    g_frame = 0;
    g_fnxf_mem_sim = true;
    return;
  }
  g_fnxf_mem_sim = false;
  if (g_frame == 4)
    Dump();
  EndFrame();
  if (++g_frame < 5) {
    g_fnxf_mem_sim = true;
    return;
  }
  Report();
  g.reset();
  g_frame = -1;
  g_next = now + 20'000'000'000ull;
}
