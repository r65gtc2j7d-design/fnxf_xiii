// args_difftest runner: every function of the table, the same random state in both trees, the same trace?
#define NOMINMAX
#include <windows.h>
#include <immintrin.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <unordered_map>
#include <array>
#include <vector>
struct State { uint8_t *base; uint64_t hash, rng; uint32_t ticks, limit, dirty_count; uint32_t *dirty; uint8_t *saved, *flag; uint32_t calls; uint64_t *trace; uint32_t traced; };
struct Map { size_t guest; void *host; };
static const char *Tag(uint64_t t, char *b) {
  if (t == 1) return "call target"; if (t == 2) return "call r1"; if (t == 3) return "call lr";
  if (t >= 10 && t < 18) sprintf(b, "call r%d", int(t) - 7); else if (t >= 18 && t < 31) sprintf(b, "call f%d", int(t) - 17);
  else if (t >= 40 && t < 54) sprintf(b, "call v%d", int(t) - 40); else if (t == 100) return "store address"; else if (t == 101) return "store value";
  else if (t >= 300 && t < 428) sprintf(b, "call v%d", int(t) - 300);
  else sprintf(b, "tag %d", int(t));
  return b;
}
struct Exit { uint64_t r[8], f[13], r1, lr, v; };
static uint32_t g_now[3];  // the function, trial and side that run: named if they stop the program
static LONG WINAPI Stopped(EXCEPTION_POINTERS *e) {
  printf("STOPPED by %08lX in %08X trial %u side %u, mxcsr %lX, at %p\n", e->ExceptionRecord->ExceptionCode, g_now[0], g_now[1], g_now[2],
         e->ContextRecord->MxCsr, e->ExceptionRecord->ExceptionAddress);
  const DWORD64 *sp = reinterpret_cast<const DWORD64 *>(e->ContextRecord->Rsp);
  for (int i = -1, n = 0; i < 400 && n < 6; ++i) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = {};
    const DWORD64 a = i < 0 ? DWORD64(e->ExceptionRecord->ExceptionAddress) : sp[i];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, LPCSTR(a), &m)) continue;
    GetModuleFileNameA(m, name, sizeof(name));
    printf("  %s + %llX\n", strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name, a - DWORD64(m));
    ++n;
  }
  fflush(stdout);
  return EXCEPTION_EXECUTE_HANDLER;
}
typedef int (*RunT)(State *, void *, uint64_t, Exit *);
int main(int argc, char **argv) {
  const int part = atoi(argv[1]), parts = atoi(argv[2]), trials = atoi(argv[3]);
  const unsigned limit = argc > 4 ? atoi(argv[4]) : 20000;
  const char *dll[2] = {argc > 5 ? argv[5] : "dt_off.dll", argc > 6 ? argv[6] : "dt_on.dll"};
  SetUnhandledExceptionFilter(Stopped);
  Map *t[2]; RunT run[2];
  for (int i = 0; i < 2; ++i) {
    HMODULE m = LoadLibraryA(dll[i]);
    if (!m) { printf("no %s (%lu)\n", dll[i], GetLastError()); return 2; }
    t[i] = reinterpret_cast<Map *(*)()>(GetProcAddress(m, "Table"))();
    run[i] = reinterpret_cast<RunT>(GetProcAddress(m, "Run"));
  }
  // DT_MASKS=FILE (tools/vec_locals.py --masks): the vector registers to compare, "call LO HI" and "ADDRESS LO HI"
  std::unordered_map<size_t, std::array<uint64_t, 2>> vexit;
  std::array<uint64_t, 2> vcall{};
  typedef void (*MasksT)(uint64_t, uint64_t, uint64_t, uint64_t);
  MasksT masks[2] = {};
  if (const char *f = getenv("DT_MASKS")) {
    FILE *in = fopen(f, "r");
    if (!in) { printf("no %s\n", f); return 2; }
    char w[32]; unsigned long long lo, hi;
    while (fscanf(in, "%31s %llx %llx", w, &lo, &hi) == 3)
      if (!strcmp(w, "call")) vcall = {lo, hi}; else if (w[0] == '8') vexit[strtoul(w, nullptr, 16)] = {lo, hi};
    fclose(in);
    for (int i = 0; i < 2; ++i) masks[i] = reinterpret_cast<MasksT>(GetProcAddress(LoadLibraryA(dll[i]), "VectorMasks"));
    printf("%zu masks\n", vexit.size());
  }
  State s{};
  s.limit = limit;
  s.base = static_cast<uint8_t *>(VirtualAlloc(nullptr, 0x1000000 + 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  s.dirty = new uint32_t[0x50000], s.saved = static_cast<uint8_t *>(malloc(0x50000 * 64)), s.flag = static_cast<uint8_t *>(calloc(0x50000, 1));
  std::mt19937_64 rng(12345);
  for (uint32_t a = 0; a < 0x1010000; a += 4) {
    const uint64_t r = rng();
    uint32_t w;
    switch (r & 15) {
      case 0: case 1: case 2: case 3: w = 0; break;
      case 4: case 5: case 6: w = (r >> 8) & 31; break;
      case 7: { float f = float(int32_t(r >> 32)) * 1e-8f; memcpy(&w, &f, 4); break; }
      case 8: w = uint32_t(r >> 32); break;
      case 9: w = r & 0x10000 ? 0xFFFFFFFF : (uint32_t(r >> 32) & 0x807FFFFF) | 0x1F800000; break;  // -1, or about 2^-64: a product near the denormals
      default: w = 0x40000000u | (uint32_t(r >> 16) & 0xFFFFF0);
    }
    w = _byteswap_ulong(w);
    memcpy(s.base + a, &w, 4);
  }
  constexpr uint64_t kPoison = 0x7FF4DEAD5A5A5A50ull;  // dt.h: undefined after a direct call, in the "on" tree
  const uint32_t only = getenv("DT_ONLY") ? strtoul(getenv("DT_ONLY"), nullptr, 16) : 0;  // one function
  static std::vector<uint64_t> tr[2] = {std::vector<uint64_t>(200002), std::vector<uint64_t>(200002)};
  // What a direct call leaves undefined may be handed to a call out of the recompiled code, left at the exit or spilled
  // (a varargs function saves r4-r10 whatever was passed), and nothing else: used in an address, a value or a branch it
  // makes the traces differ.
  auto undefined = [&](uint64_t tag, uint64_t on) {
    if (tag >= 10 && tag < 31) return on == kPoison;
    if (tag == 101) return on == kPoison || on == uint32_t(kPoison) || on == uint16_t(kPoison) || on == uint8_t(kPoison);
    return false;
  };
  auto undefined_bytes = [&](uint64_t off, uint64_t on) {  // final memory: the bytes that differ are the marker's
    for (int z = 0; z < 64; z += 8) {
      const uint8_t x = uint8_t(on >> z);
      if (x != uint8_t(off >> z) && x != 0x7F && x != 0xF4 && x != 0xDE && x != 0xAD && x != 0x5A && x != 0x50) return false;
    }
    return true;
  };
  long long n = 0, funcs = 0, finished = 0, same = 0, others = 0, calls = 0, bad = 0, undef = 0, events = 0, spilled = 0;
  for (size_t i = part; t[0][i].host || t[0][i].guest; ) {
    if (t[0][i].guest != t[1][i].guest) { printf("tables differ at %zu\n", i); return 3; }
    if (only && t[0][i].guest != only) { for (int q = 0; q < parts; ++q) if (!t[0][i].host && !t[0][i].guest) break; else ++i; continue; }
    ++funcs;
    if (masks[0]) {
      const auto m = vexit.find(t[0][i].guest);  // a function the pass does not know: every register
      const std::array<uint64_t, 2> x = m == vexit.end() ? std::array<uint64_t, 2>{~0ull, ~0ull} : m->second;
      for (auto *f : masks) f(vcall[0], vcall[1], x[0] | 0xFFFFFFFF00000000ull, x[1]);  // v32-v63 always
    }
    bool wrong = false;
    for (int k = 0; k < trials; ++k) {
      const uint64_t seed = (uint64_t(t[0][i].guest) << 20) + k;
      Exit e[2]; int d[2]; uint32_t c[2], nt[2], tk[2]; uint64_t h[2];
      for (int j = 0; j < 2; ++j) {
        g_now[0] = uint32_t(t[0][i].guest), g_now[1] = uint32_t(k), g_now[2] = uint32_t(j);
        s.trace = tr[j].data(), s.traced = 0;
        _mm_setcsr(0x1F80);  // the rounding mode and flags the last run left
        d[j] = run[j](&s, t[j][i].host, seed, &e[j]), c[j] = s.calls, nt[j] = s.traced, tk[j] = s.ticks, h[j] = 0;
      }
      ++n, finished += d[0], calls += c[0], events += nt[0];
      uint32_t q = 0;
      for (; q < nt[0] && q < nt[1]; ++q) {
        if (tr[0][2 * q] != tr[1][2 * q]) break;
        if (tr[0][2 * q + 1] == tr[1][2 * q + 1]) continue;
        if (tr[0][2 * q] == 201 && undefined_bytes(tr[0][2 * q + 1], tr[1][2 * q + 1])) { ++spilled; continue; }
        if (!undefined(tr[0][2 * q], tr[1][2 * q + 1])) break;
        ++undef;
      }
      const char *why = nullptr;
      if (q != nt[0] || q != nt[1]) why = "trace";
      else if (d[0] != d[1] || c[0] != c[1]) why = "end";
      else if (d[0]) {
        if (e[0].r1 != e[1].r1) why = "r1";
        else if (e[0].v != e[1].v) why = "vectors";
        else if (e[0].r[0] != e[1].r[0]) why = "r3";
        else if (e[0].f[0] != e[1].f[0] && e[1].f[0] != kPoison) why = "f1";
        for (int z = 1; z < 8; ++z) others += e[0].r[z] != e[1].r[z] && e[1].r[z] != kPoison;
        for (int z = 1; z < 13; ++z) others += e[0].f[z] != e[1].f[z] && e[1].f[z] != kPoison;
      }
      if (!why) { ++same; continue; }
      if (wrong) continue;
      wrong = true, ++bad;
      char b[2][32]; uint32_t lr = 0, tgt = 0;
      for (uint32_t z = q; z-- > 0;) { if (!lr && tr[0][2 * z] == 3) lr = uint32_t(tr[0][2 * z + 1]); if (tr[0][2 * z] == 1) { tgt = uint32_t(tr[0][2 * z + 1]); break; } }
      const bool more = q < nt[0] && q < nt[1];
      printf("DIFF %zX trial %d %s: %s / %s %llX / %llX (r3 %llX / %llX; last call: target %X lr %X; event %u of %u/%u, done %d/%d ticks %u/%u)\n", t[0][i].guest, k, why,
             more ? Tag(tr[0][2 * q], b[0]) : "-", more ? Tag(tr[1][2 * q], b[1]) : "-", more ? tr[0][2 * q + 1] : 0, more ? tr[1][2 * q + 1] : 0,
             e[0].r[0], e[1].r[0], tgt, lr, q, nt[0], nt[1], d[0], d[1], tk[0], tk[1]);
      if (const char *w = getenv("DT_EVENTS"))  // the events before the first difference (and the undefined ones handed out)
        for (uint32_t z = q > unsigned(atoi(w)) ? q - atoi(w) : 0; z < q + 3 && z < nt[0] && z < nt[1]; ++z)
          if (tr[0][2 * z] < 4 || tr[0][2 * z] >= 100 || tr[0][2 * z + 1] != tr[1][2 * z + 1])
            printf("  %u %s %llX / %s %llX%s\n", z, Tag(tr[0][2 * z], b[0]), tr[0][2 * z + 1], Tag(tr[1][2 * z], b[1]), tr[1][2 * z + 1], tr[0][2 * z + 1] != tr[1][2 * z + 1] ? "  <" : "");
    }
    for (int q = 0; q < parts; ++q) if (!t[0][i].host && !t[0][i].guest) break; else ++i;
  }
  printf("part %d: %lld functions, %lld trials, %lld ran to the end, %lld calls out, %lld words compared (%lld undefined ones handed out or spilled, %lld words of final memory hold one), %lld same; functions that differ %lld; other registers left different %lld\n",
         part, funcs, n, finished, calls, events, undef, spilled, same, bad, others);
  return bad != 0;
}
