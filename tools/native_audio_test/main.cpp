// perf/exact-cpu: the native audio loops against the recompiled originals, on the console (build.py makes the NRO).
// Every trial runs the original, puts memory and context back, runs the native one and compares: the guest window with
// its store cards, the context, the FPCR. The two filters that were native already (7260, 7178) are compared with that
// version for the context (the recompiled ones keep r11 and others in locals now) and for NaNs (its sign of a NaN from
// fnmsub is the older one), with the recompiled originals for the memory of every other trial. Then the time of each on ordinary sound. The result is on the screen and in
// sdmc:/switch/audio_test.txt.
#include <switch.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include "harness.h"

static FILE *g_file;
static void Say(const char *f, ...) {
  char b[256];
  va_list a;
  va_start(a, f);
  vsnprintf(b, sizeof b, f, a);
  va_end(a);
  fputs(b, stdout);
  if (g_file)
    fputs(b, g_file), fflush(g_file);
  consoleUpdate(nullptr);
}

static uint64_t g_seed = 0x9E3779B97F4A7C15ull;
static uint32_t R() {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 7, g_seed ^= g_seed << 17;
  return uint32_t(g_seed >> 16);
}
static uint32_t R(uint32_t n) { return R() % n; }
static float Bits(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
static uint32_t ToBits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
// kind 0 sound, 1 sound with silences, 2 any exponent, 3 denormals and zeros, 4 anything (NaNs, infinities)
static float Value(int kind) {
  const float s = (int32_t(R()) / 2147483648.0f);
  switch (kind) {
    case 0: return s;
    case 1: return R(3) ? s * 1e-3f : 0.0f;
    case 2: return Bits((R() & 0x807FFFFF) | ((64 + R(126)) << 23));
    case 3: return R(3) ? Bits(R() & 0x80FFFFFF) : (R(2) ? 0.0f : -0.0f);
    default: return R(8) ? s : Bits(R() | (R(2) ? 0x7F800000 : 0));
  }
}

constexpr uint32_t kRegion = 0xC800;  // the part of the window used, cards included
constexpr uint32_t kStruct = 0x8000, kLow = 0x8100, kBand = 0x8200, kGain = 0x8300, kChange = 0x8400, kStack = 0x7000;
constexpr uint32_t kIn = 0x9000, kOut = 0xB000;
static uint8_t *g_base, *g_before, *g_after;

static void PutU(uint32_t ea, uint32_t v) {
  v = __builtin_bswap32(v);
  memcpy(g_base + ea, &v, 4);
}
static void PutF(uint32_t ea, float v) { PutU(ea, ToBits(v)); }

struct Case {
  const char *name;
  void (*original)(PPCContext &, uint8_t *), (*native)(PPCContext &, uint8_t *), (*before)(PPCContext &, uint8_t *);
  int family;  // 0 mono, 1 stereo, 2 interleaved, 3 resampler, 4 two to six, 5 mix
  bool registers;
};
static const Case kCases[] = {
    {"7260 mono", Original7260, Native7260, Before7260, 0, true},
    {"7310 stereo", Original7310, Native7310, Original7310, 1, true},
    {"7178 canaux", Original7178, Native7178, Before7178, 2, true},
    {"49D8 reechant.", Original49D8, Native49D8, Original49D8, 3, false},
    {"BFF28 2 vers 6", OriginalFF28, NativeFF28, OriginalFF28, 4, false},
    {"BFA90 mixage", OriginalFA90, NativeFA90, OriginalFA90, 5, false},
};

static void Prepare(const Case &c, int kind, uint32_t size, bool timing) {
  const int fam = c.family;
  for (uint32_t ea = 0; ea < 0x100; ea += 4)
    PutU(ea, R());  // the cards
  for (uint32_t ea = kIn; ea < kRegion; ea += 4)
    PutF(ea, Value(kind));
  for (uint32_t i = 0; i < 64; ++i)
    PutF(kLow + 4 * i, Value(kind)), PutF(kBand + 4 * i, Value(kind)), PutF(kGain + 4 * i, Value(kind == 4 ? 4 : R(2) ? 0 : kind)),
        PutF(kChange + 4 * i, Value(kind == 4 ? 4 : 0) * 1e-3f);
  PutF(kPcmScale, 1.0f / 32768.0f), PutF(kOneAt, 1.0f);
  for (uint32_t i = 0; i < 16; ++i)
    PutU(kStruct + 4 * i, R());
  const bool same = !timing && R(3) == 0;
  uint32_t out = same ? kIn : kOut;
  if (!timing && !same && R(12) == 0)
    out = kIn + 4 * R(40);  // overlapping
  PutU(kStruct, kIn);
  PutU(kStruct + 4, out);
  if (fam <= 2) {
    const uint32_t channels = fam == 2 ? (timing ? 6 : 1 + R(9)) : fam + 1;
    PutU(kStruct + 8, kLow), PutU(kStruct + 12, kBand);
    PutU(kStruct + 16, timing ? size * channels : fam == 2 ? size * channels + (R(4) ? 0 : R(channels)) : size);
    PutU(kStruct + 20, channels);
    PutU(kStruct + 24, timing ? 0 : R(5));
    PutF(kStruct + 28, kind == 4 ? Value(4) : 0.01f + 1.2f * (R(1000) / 1000.0f));
    PutF(kStruct + 32, kind == 4 ? Value(4) : 0.05f + 1.5f * (R(1000) / 1000.0f));
    if (!timing && R(6) == 0) {  // a step whose double result is halfway between two singles, the exact one is not
      const uint32_t w = R(channels), odd = 0x3F800001u | (R() & 0x7FFFFE);
      for (uint32_t i = 0; i < 64; ++i)
        PutF(kLow + 4 * i, 0.0f);
      PutF(kStruct + 32, 0.0f), PutU(kStruct + 28, 0x33800001);        // f = 2^-24 (1 + 2^-23)
      PutU(kBand + 4 * w, odd), PutU(kIn + 4 * w, 0x3F7FFFFE);         // x = 1 - 2^-23
    }
  } else if (fam == 3) {
    const uint32_t count = 2 * (timing ? size * 2 : 2 + R(200));
    for (uint32_t ea = kIn; ea < kIn + 0x2000; ea += 4)
      PutU(ea, R());
    PutU(kStruct + 4, kOut), PutU(kStruct + 8, kLow + 0x20);
    PutF(kStruct + 12, R(1000) / 1000.0f), PutF(kStruct + 16, timing ? 0.91875f : R(4) ? 0.1f + R(3000) / 1000.0f : float(1 + R(2)));
    PutU(kStruct + 24, count);
    PutU(kStruct + 28, timing ? size * 2 : 2 * R(130));
    PutU(kStruct + 36, timing ? 0 : 2 * R(3) - (R(2) ? 2 : 0));
  } else {
    PutU(kStruct + 4, kOut);
    PutU(kStruct + 8, kGain), PutU(kStruct + 12, R(2) ? kChange : 0);
    const uint32_t ins = timing ? 1 : 1 + R(6);
    PutU(kStruct + 20, fam == 4 ? 2 * size : ins * size);
    PutU(kStruct + 24, ins), PutU(kStruct + 28, timing ? 1 : R(7));
    PutU(kStruct + 32, R(2)), PutU(kStruct + 36, R(2) ? 1 : 0);
    if (fam == 5 && !timing && R(3) == 0)
      PutU(kStruct + 4, kIn);
  }
}

static void Context(PPCContext &ctx, bool random) {
  auto *p = reinterpret_cast<uint8_t *>(&ctx);
  memset(p, 0, sizeof ctx);
  if (random)
    for (int i = 0; i < 32; ++i)
      (&ctx.r0)[i].u64 = (uint64_t(R()) << 32) | R();
  ctx.r1.u64 = kStack;
  ctx.r3.u64 = kStruct;
  ctx.lr = R();
  ctx.fpscr.InitHost();
}

// every field the same, a NaN in a float register like any other NaN there
static bool SameContext(const PPCContext &a, const PPCContext &b) {
  auto *x = reinterpret_cast<const uint8_t *>(&a), *y = reinterpret_cast<const uint8_t *>(&b);
  for (size_t i = 0; i < sizeof a; i += 8) {
    double p, q;
    memcpy(&p, x + i, 8), memcpy(&q, y + i, 8);
    if (memcmp(x + i, y + i, 8) != 0 && !(p != p && q != q))
      return false;
  }
  return true;
}

static void Compare(const Case &c, int trials) {
  int wrong = 0, wrong_ctx = 0, nan = 0;
  g_redo = 0;
  alignas(64) static PPCContext a, b, start;
  for (int t = 0; t < trials; ++t) {
    // the last kind (NaNs) only where the native code promises the same NaN bits: the filters
    const int kind = R(c.family <= 2 ? 5 : 4);
    Prepare(c, kind, R(4) ? R(100) : R(6), false);
    Context(start, true);
    if (R(2))
      start.fpscr.enableFlushMode();
    memcpy(g_before, g_base, kRegion);
    a = start;
    a.fpscr.setcsr(a.fpscr.csr);
    c.original(a, g_base);
    memcpy(g_after, g_base, kRegion);
    memcpy(g_base, g_before, kRegion);
    if (c.before != c.original) {
      a = start;
      a.fpscr.setcsr(a.fpscr.csr);
      c.before(a, g_base);
      if (kind == 4)
        memcpy(g_after, g_base, kRegion);
      memcpy(g_base, g_before, kRegion);
    }
    b = start;
    b.fpscr.setcsr(b.fpscr.csr);
    c.native(b, g_base);
    memset(g_base + kStack - 0x400, 0, 0x400), memset(g_after + kStack - 0x400, 0, 0x400);  // below the stack pointer
    if (memcmp(g_base, g_after, kRegion) != 0) {
      bool only_nan = true;  // every differing word a NaN on both sides
      for (uint32_t i = 0; i < kRegion; i += 4) {
        uint32_t x, y;
        memcpy(&x, g_base + i, 4), memcpy(&y, g_after + i, 4);
        if (x != y && !(Bits(__builtin_bswap32(x)) != Bits(__builtin_bswap32(x)) && Bits(__builtin_bswap32(y)) != Bits(__builtin_bswap32(y))))
          only_nan = false;
      }
      if (only_nan)
        ++nan;
      else if (!wrong++)
        for (uint32_t i = 0; i < kRegion; ++i)
          if (g_base[i] != g_after[i]) {
            Say("  %s essai %d: octet %05X %02X au lieu de %02X\n", c.name, t, unsigned(i), g_base[i], g_after[i]);
            break;
          }
    }
    if (c.registers ? !SameContext(a, b) : a.fpscr.csr != b.fpscr.csr) {
      if (!wrong_ctx++)
        for (uint32_t i = 0; i < sizeof a; ++i)
          if (reinterpret_cast<uint8_t *>(&a)[i] != reinterpret_cast<uint8_t *>(&b)[i]) {
            Say("  %s essai %d: contexte +%u (r3 est a +%u)\n", c.name, t, unsigned(i),
                unsigned(reinterpret_cast<uint8_t *>(&a.r3) - reinterpret_cast<uint8_t *>(&a)));
            break;
          }
    }
  }
  start.fpscr.disableFlushMode();
  Say("%-14s %d essais: memoire %d, contexte %d, NaN seuls %d; refaits %u\n", c.name, trials, wrong, wrong_ctx, nan, g_redo);
}

static void Time(const Case &c) {
  double us[3];
  void (*f[3])(PPCContext &, uint8_t *) = {c.original, c.before, c.native};
  static PPCContext ctx;
  const uint64_t seed = g_seed;
  for (int k = 0; k < 3; ++k) {
    g_seed = seed;
    Prepare(c, 0, 128, true);
    Context(ctx, false);
    const PPCContext start = ctx;
    uint64_t best = ~0ull;
    for (int r = 0; r < 200; ++r) {
      uint64_t t0 = armGetSystemTick();
      for (int i = 0; i < 20; ++i) {
        PutU(kStruct + 12, c.family == 3 ? ToBits(0.25f) : c.family <= 2 ? kBand : 0);
        PutU(kStruct + 36, 0);
        ctx = start;
        f[k](ctx, g_base);
      }
      t0 = armGetSystemTick() - t0;
      if (t0 < best)
        best = t0;
    }
    us[k] = armTicksToNs(best) / 20000.0;
  }
  Say("%-14s us/128 trames: %.2f, actuel %.2f, nouveau %.2f, x%.2f\n", c.name, us[0], us[1], us[2], us[1] / us[2]);
}

int main() {
  consoleInit(nullptr);
  g_file = fopen("sdmc:/switch/audio_test.txt", "w");
  uint8_t *raw = static_cast<uint8_t *>(aligned_alloc(0x1000, 0x100000 + 2 * kRegion));
  g_base = raw, g_before = raw + 0x100000, g_after = g_before + kRegion;
  memset(raw, 0, 0x100000 + 2 * kRegion);
  Say("Boucles audio natives contre originales\n");
  for (const Case &c : kCases)
    Time(c);
  for (const Case &c : kCases)
    Compare(c, 40000);
  Say("FIN\n");
  if (g_file)
    fclose(g_file);
  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);
  while (appletMainLoop()) {
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
      break;
    consoleUpdate(nullptr);
  }
  consoleExit(nullptr);
  return 0;
}
