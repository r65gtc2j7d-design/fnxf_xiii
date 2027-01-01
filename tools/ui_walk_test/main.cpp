// perf/exact-cpu (2026-12-29): movies made at random, each looked up several times by the generated loop and by
// fnxf_xiii_native_ui_walk: the same answer, the same calls, the same guest memory, the stack below the caller included.
#include <rex/ab_trial.h>
#include <rex/hook.h>
#include <rex/ppc.h>

#include "fnxf_xiii_ui_walk.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>
#include <windows.h>

std::atomic<uint32_t> g_rex_ab_flip{0};
extern bool g_cvar_fnxf_xiii_native_ui_walk, g_cvar_fnxf_xiii_native_ui_walk_verify;
extern "C" void FnxfXiiiUiWalkForget();
namespace rex::syscount { void CensusSite(uint32_t) {} }
REX_EXTERN(__imp__sub_82585A68);

namespace {
constexpr uint32_t kMovie = 0x82100000, kEnd = 0x82200000, kStack = 0x82280000, kStackSize = 0x4000, kObjects = 0x82300000, kSelf = 0x82310000;
uint8_t *g_base;
uint64_t g_seed = 0x9E3779B97F4A7C15ull, g_calls;
uint32_t Rnd() { g_seed ^= g_seed << 13, g_seed ^= g_seed >> 7, g_seed ^= g_seed << 17; return uint32_t(g_seed >> 20); }
void Put(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v), memcpy(g_base + ea, &v, 4); }
uint32_t Up(uint32_t v) { return (v + 15) & ~15u; }

std::vector<uint32_t> g_ids;
int g_elements;
uint32_t g_head, g_definitions;  // where the movie has them
// The layout sub_82584E08 and sub_82585A68 read: a header, a table of elements, the elements with their tracks and keys
// one after the other, then the table of definitions and what they describe.
void MakeMovie(int max_elements) {
  uint32_t at = kMovie;
  for (uint32_t a = kMovie; a < kMovie + 0x200; a += 4) Put(a, Rnd());
  Put(kMovie + 4, Rnd() % 2 ? 1 : Rnd() % 4);
  const uint32_t version = Rnd() % 5 ? 1004 + Rnd() % 4 : Rnd() % 2 ? 1003 : 1008;
  Put(kMovie + 16, version);
  const uint32_t head = Up(kMovie + 128 + (version - 1004 <= 3 ? 16 : 0));
  g_elements = Rnd() % 12 ? 1 + Rnd() % max_elements : 0;
  Put(head, Rnd() % 20 ? g_elements : g_elements ? g_elements : -int(Rnd() % 3));
  at = Up(head + 16 + 4 * g_elements);
  for (int i = 0; i < g_elements; ++i) {
    const uint32_t e = at, type = Rnd() % 9, tracks = Rnd() % 3 ? Rnd() % 6 : 0;
    Put(head + 16 + 4 * i, e);
    for (uint32_t a = 0; a < 112; a += 4) Put(e + a, Rnd());
    Put(e, type), Put(e + 96, tracks ? tracks : -int(Rnd() % 2));
    at = Up(e + 112 + 4 * tracks);
    if (!tracks && __builtin_bswap32(*(uint32_t *)(g_base + e + 96)) == 0xFFFFFFFFu) at = Up(e + 112 - 4);
    for (uint32_t t = 0; t < tracks; ++t) {
      const uint32_t track = at, keys = at + 32, n = Rnd() % 5;
      Put(e + 112 + 4 * t, track);
      for (uint32_t a = 0; a < 32; a += 4) Put(track + a, Rnd());
      Put(track + 16, n);
      at = Up(keys + 4 * n);
      for (uint32_t k = 0; k < n; ++k) {
        const uint32_t key = at, values = Rnd() % 4;
        Put(keys + 4 * k, key);
        for (uint32_t a = 0; a < 16; a += 4) Put(key + a, Rnd());
        Put(key + 8, values);
        at = ((key + 4 * values + 31) & ~15u) + 32 * values;
      }
    }
    if (type == 0) at += 16;
    if (type == 4) { const uint32_t n = Rnd() % 4; Put(at, n), at += 16 * (n + 1); }
    if (type == 5 || type == 6) at += 48;
  }
  g_head = head;
  const uint32_t defs = g_definitions = Up(at), count = Rnd() % 10 ? 1 + Rnd() % 24 : 0;
  g_ids.assign(1, Rnd());
  Put(defs, count);
  at = Up(defs + 16 + 4 * count);
  uint32_t def = at + 0x8000;
  for (uint32_t i = 0; i < count; ++i, def += 16) {
    Put(defs + 16 + 4 * i, def), Put(def, Rnd() % 8), Put(def + 4, Rnd() % 6 ? 1000 + i : 1000 + Rnd() % 8);
    g_ids.push_back(1000 + i);
  }
  for (uint32_t a = at; a < at + 0x1000; a += 4) Put(a, Rnd() % 3 ? Rnd() % 40 : Rnd());
  if (def + 0x1000 > kEnd) std::abort();
}
}  // namespace

// a stand-in: notes who, the arguments, r1; answers an address, a memory request sometimes 0
uint64_t Made(PPCContext &ctx, uint32_t who, std::initializer_list<uint64_t> args) {
  auto mix = [](uint64_t v) { g_calls = (g_calls ^ v) * 0x9E3779B97F4A7C15ull, g_calls ^= g_calls >> 29; };
  mix(who), mix(ctx.r1.u64);
  for (uint64_t v : args) mix(v);
  if (who == 0x824DD380) return g_calls % 7 ? kObjects + uint32_t(g_calls >> 8 & 0x7F) * 16 : 0;
  Put(kObjects + uint32_t(g_calls >> 16 & 0xFFF) * 4, uint32_t(g_calls));
  return kObjects + uint32_t(g_calls >> 8 & 0x7F) * 16;
}

int main(int argc, char **argv) {
  if (argc > 1) g_seed = strtoull(argv[1], nullptr, 0) * 0x9E3779B97F4A7C15ull | 1;
  const int movies = argc > 2 ? atoi(argv[2]) : 60000;
  g_base = static_cast<uint8_t *>(VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS));
  VirtualAlloc(g_base, 0x100000, MEM_COMMIT, PAGE_READWRITE);
  VirtualAlloc(g_base + 0x82000000, 0xC40000, MEM_COMMIT, PAGE_READWRITE);
  g_cvar_fnxf_xiii_native_ui_walk_verify = false;
  struct Seen {
    uint8_t stack[kStackSize], objects[0x8000], cards[0x400];
    uint64_t calls, r1, r3;
    bool operator==(const Seen &) const = default;
  };
  static uint8_t stack[kStackSize], objects[0x8000];
  static Seen seen[2];
  static PPCContext x;
  long long misplaced = 0, lookups = 0, wrong = 0, found = 0, elements = 0;
  for (int m = 0; m < movies; ++m) {
    MakeMovie(m % 50 ? 12 : 150);
    if (g_elements && Up(fnxf_xiii::ui_walk::Add(g_base, g_head, Up(g_head + 16 + 4 * g_elements)).cursor) != g_definitions) ++misplaced;
    Put(kSelf, Rnd()), Put(kSelf + 4, Rnd() % 60 ? kMovie : 0);
    FnxfXiiiUiWalkForget();
    for (int k = 1 + Rnd() % 6; k-- > 0;) {
      const uint32_t id = g_ids[Rnd() % g_ids.size()];
      const uint64_t calls = Rnd();
      for (uint8_t &b : stack) b = uint8_t(Rnd());
      for (uint8_t &b : objects) b = uint8_t(Rnd());
      for (int native = 0; native < 2; ++native) {
        memcpy(g_base + kStack - kStackSize, stack, kStackSize), memcpy(g_base + kObjects, objects, sizeof objects);
        memset(&x, 0, sizeof x), x.fpscr.InitHost();
        x.r1.u64 = kStack - 0x400, x.r3.u64 = kSelf, x.r4.u64 = id, x.lr = 0x82586088;
        memset(g_base + 0x82000, 1, 0x400), g_calls = calls;
        g_cvar_fnxf_xiii_native_ui_walk = native != 0;
        __imp__sub_82585A68(x, g_base);
        x.fpscr.disableFlushMode();
        Seen &s = seen[native];
        memcpy(s.stack, g_base + kStack - kStackSize, kStackSize), memcpy(s.objects, g_base + kObjects, sizeof objects);
        memcpy(s.cards, g_base + 0x82000, sizeof s.cards), s.calls = g_calls, s.r1 = x.r1.u64, s.r3 = x.r3.u64;
      }
      ++lookups, found += seen[0].r3 != 0, elements += g_elements;
      if (!(seen[0] == seen[1]) && wrong++ < 5)
        printf("film %d, %d elements: pile %d, objets %d, cartes %d, appels %d, r3 %d\n", m, g_elements,
               memcmp(seen[0].stack, seen[1].stack, kStackSize) != 0, memcmp(seen[0].objects, seen[1].objects, sizeof objects) != 0,
               memcmp(seen[0].cards, seen[1].cards, 0x400) != 0, seen[0].calls != seen[1].calls, seen[0].r3 != seen[1].r3);
    }
  }
  printf("films dont les definitions ne sont pas ou la boucle les cherche: %lld\n", misplaced);
  wrong += misplaced;
  printf("%d films, %lld recherches (%lld trouvees, %.1f elements en moyenne): %lld differences\n", movies, lookups, found,
         double(elements) / double(lookups), wrong);
  // the time of one movie's lookups, the loop then the walk
  Put(kSelf + 4, kMovie);
  for (int size : {20, 60, 120}) {
    do MakeMovie(size); while (g_elements < size * 3 / 4);
    double ns[2];
    for (int native = 0; native < 2; ++native) {
      g_cvar_fnxf_xiii_native_ui_walk = native != 0;
      const auto t0 = std::chrono::steady_clock::now();
      for (int r = 0; r < 200; ++r) {
        FnxfXiiiUiWalkForget();
        for (int k = 0; k < g_elements; ++k) x.r1.u64 = kStack - 0x400, x.r3.u64 = kSelf, x.r4.u64 = 7, __imp__sub_82585A68(x, g_base);
      }
      ns[native] = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 200;
    }
    printf("film de %d elements, un objet chacun (PC): original %.1f us, raccourci %.1f us\n", g_elements, ns[0] / 1000, ns[1] / 1000);
  }
  return wrong != 0;
}
