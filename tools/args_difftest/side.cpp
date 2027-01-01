// one generated tree as a DLL: its function table, a way in, and what its code calls outside
#include "fnxf_xiii_init.h"
#include <bit>
namespace dt {
State *g;
void Abort() { throw Stop{}; }
static uint64_t Next() {
  uint64_t z = (g->rng += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  return z ^ (z >> 27);
}
uint64_t Word() {  // a plausible register: a pointer into the window, a small number, anything
  const uint64_t r = Next();
  switch (r & 15) {
    case 0: case 1: return 0;
    case 2: case 3: case 4: return (r >> 8) & 15;
    case 5: return uint64_t(int64_t(int32_t(r >> 32)));
    case 6: return (r >> 8) & 0x3FF;
    default: return 0x40000000u | ((r >> 16) & 0xFFFFF0);
  }
}
double Real() {
  const uint64_t r = Next();
  if ((r & 7) == 0) return 0.0;
  if ((r & 7) == 1) return double(int64_t((r >> 8) & 255));
  if ((r & 63) == 2) return std::bit_cast<double>(r >> 12);  // a denormal double
  if ((r & 7) == 2) return double(std::bit_cast<float>((uint32_t(r >> 32) & 0x807FFFFF) | (r >> 8 & 1 ? 0x1F800000 : 0)));  // a denormal single, or about 2^-64
  return double(float(int64_t(r)) * 1.1e-18f);
}
template <class F> static void Volatile(PPCContext &c, F f) {
  f(c.r3), f(c.r4), f(c.r5), f(c.r6), f(c.r7), f(c.r8), f(c.r9), f(c.r10);
  f(c.f1), f(c.f2), f(c.f3), f(c.f4), f(c.f5), f(c.f6), f(c.f7), f(c.f8), f(c.f9), f(c.f10), f(c.f11), f(c.f12), f(c.f13);
}
// Which vector registers count: v0-v13 at a call out and all at the exit, or what tools/vec_locals.py --masks says a
// call out may read and a caller may read; then a call out also gives every vector register back changed.
static uint64_t vcall[2] = {0x3FFF, 0}, vexit[2] = {~0ull, ~0ull};
static bool vchange = false;
static void Vectors(PPCContext &c) {
  uint64_t *p = reinterpret_cast<uint64_t *>(&c.v0);
  for (int n = 0; n < 128; ++n)
    if (vcall[n >> 6] >> (n & 63) & 1) Mix(p[2 * n], n < 14 ? 40 + n : 300 + n), Mix(p[2 * n + 1], n < 14 ? 40 + n : 300 + n);
  if (vchange) for (int i = 0; i < 256; ++i) p[i] = Next();
}
// perf/exact-cpu (2026-12-30): a function may be entered, or come back to, in either float mode (tools/float_modes.py)
void AnyMode(PPCContext &c) { if (Next() >> 40 & 1) c.fpscr.enableFlushModeUnconditional(); else c.fpscr.disableFlushModeUnconditional(); }
void Leave(PPCContext &c, uint32_t target) {
  Tick(), ++g->calls;
  if (!c.fpscr.csr) c.fpscr.InitHost();  // a context of its own (native code that calls the game's)
  c.fpscr.disableFlushModeUnconditional();  // what follows is the same in both sides, whatever mode each was in
  Mix(target, 1), Mix(c.r1.u64, 2), Mix(c.lr, 3);
  uint32_t tag = 10;
  Volatile(c, [&](PPCRegister &r) { Mix(r.u64, tag++); });
  Vectors(c);
  int i = 0;
  Volatile(c, [&](PPCRegister &r) { if (i++ < 8) r.u64 = Word(); else r.f64 = Real(); });
  AnyMode(c);
}
}  // namespace dt
extern "C" __declspec(dllexport) const PPCFuncMapping *Table() { return PPCFuncMappings; }
extern "C" __declspec(dllexport) unsigned ContextSize() { return sizeof(PPCContext); }
extern "C" __declspec(dllexport) void VectorMasks(uint64_t call_lo, uint64_t call_hi, uint64_t exit_lo, uint64_t exit_hi) {
  dt::vcall[0] = call_lo, dt::vcall[1] = call_hi, dt::vexit[0] = exit_lo, dt::vexit[1] = exit_hi, dt::vchange = true;
}
struct Exit { uint64_t r[8], f[13], r1, lr, v; };
extern "C" __declspec(dllexport) int Run(dt::State *s, PPCFunc *f, uint64_t seed, Exit *e) {
  static thread_local PPCContext *ctx = static_cast<PPCContext *>(_aligned_malloc(sizeof(PPCContext), 64));
  dt::g = s;
  s->rng = seed, s->hash = 1, s->ticks = 0, s->dirty_count = 0, s->calls = 0, s->traced = 0;
  memset(ctx, 0, sizeof *ctx);
  ctx->fpscr.InitHost();
  uint64_t *v = reinterpret_cast<uint64_t *>(&ctx->v0);
  for (int i = 0; i < 256; ++i) v[i] = dt::Next();
  uint64_t *regs[] = {&ctx->r3.u64, &ctx->r4.u64, &ctx->r5.u64, &ctx->r6.u64, &ctx->r7.u64, &ctx->r8.u64, &ctx->r9.u64, &ctx->r10.u64};
  for (auto *r : regs) *r = dt::Word();
  PPCRegister *fs[] = {&ctx->f1, &ctx->f2, &ctx->f3, &ctx->f4, &ctx->f5, &ctx->f6, &ctx->f7, &ctx->f8, &ctx->f9, &ctx->f10, &ctx->f11, &ctx->f12, &ctx->f13};
  for (auto *r : fs) r->f64 = dt::Real();
  ctx->r1.u64 = 0x40F00000, ctx->r13.u64 = 0x40E00000, ctx->lr = 0x82345678;
  dt::AnyMode(*ctx);
  int done = 1;
  try { f(*ctx, s->base); } catch (dt::Stop &) { done = 0; }
  for (int i = 0; i < 8; ++i) e->r[i] = *regs[i];
  for (int i = 0; i < 13; ++i) e->f[i] = fs[i]->u64;
  e->r1 = ctx->r1.u64, e->lr = ctx->lr;
  const uint64_t keep = s->hash;
  s->hash = 1;
  // a run that was stopped half way has no exit: a register may still be in a local
  if (done || !dt::vchange) for (int i = 0; i < 256; ++i) if (dt::vexit[i >> 7] >> (i / 2 & 63) & 1) dt::Mix(v[i]);
  e->v = s->hash, s->hash = keep;
  // the final bytes of every line touched, then the window as it was
  for (uint32_t i = 0; i < s->dirty_count; ++i) {
    uint8_t *p = s->base + size_t(s->dirty[i]) * dt::kLine;
    dt::Mix(s->dirty[i], 200);
    for (int k = 0; k < 8; ++k) { uint64_t w; memcpy(&w, p + 8 * k, 8); dt::Mix(w, 201); }
    memcpy(p, s->saved + size_t(i) * dt::kLine, dt::kLine);
    s->flag[s->dirty[i]] = 0;
  }
  return done;
}
// the hardware's estimate tables, and the diagnostics the code calls
#include "../../sdk/src/core/ppc_estimates.cpp"
extern "C" void rex_spin_hint() {}
extern "C" void RexStackForwardMismatch(const char*) { dt::Mix(0, 0xBAD3); }  // tools/stack_forward.py (-DREX_STACK_FORWARD_CHECK)
namespace rex::syscount {
void CensusSite(unsigned) {}
void Census(unsigned, unsigned __int64) {}
}
