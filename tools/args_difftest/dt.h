// perf/exact-cpu: tools/args_difftest. The environment both generated trees are compiled in (included at the end of a
// copy of the generated pch, after its own definitions). Every guest access goes to one 16 MB window (the address
// modulo 16 MB) and is counted; stores are hashed in order; a call that leaves the recompiled code (indirect, import)
// hashes the whole ABI state it hands over and gives back scrambled volatile registers.
#pragma once
#include <cstdint>
#include <cstring>
namespace dt {
struct Stop {};
struct State {
  uint8_t *base;
  uint64_t hash;
  uint64_t rng;
  uint32_t ticks, limit;
  uint32_t dirty_count;
  uint32_t *dirty;      // line numbers in first-touch order
  uint8_t *saved;       // their old bytes
  uint8_t *flag;        // per line
  uint32_t calls;
  uint64_t *trace;      // when set: (tag, value, return address of the call) of every hashed word
  uint32_t traced;
};
extern State *g;
constexpr uint32_t kMask = 0xFFFFFF, kLine = 64;
inline void Mix(uint64_t v, uint32_t tag = 0) { if (g->trace && g->traced < 100000) [[unlikely]] g->trace[2 * g->traced] = tag, g->trace[2 * g->traced++ + 1] = v; g->hash = (g->hash ^ v) * 0x9E3779B97F4A7C15ull; g->hash ^= g->hash >> 29; }
[[noreturn]] void Abort();
inline bool Tick() {
  if (++g->ticks > g->limit) [[unlikely]] Abort();
  return false;
}
inline void Touch(uint32_t a) {
  const uint32_t l = a / kLine;
  if (!g->flag[l]) [[unlikely]] {
    g->flag[l] = 1;
    memcpy(g->saved + size_t(g->dirty_count) * kLine, g->base + size_t(l) * kLine, kLine);
    g->dirty[g->dirty_count++] = l;
  }
}
inline uint8_t *Load(uint32_t ea) { Tick(); return g->base + (ea & kMask); }
inline uint8_t *Store(uint32_t ea, uint32_t n, uint64_t v) {
  Tick(); Mix(ea * 8ull + n, 100); Mix(v, 101); ea &= kMask; Touch(ea); Touch((ea + n - 1)); return g->base + ea;
}
// an address a vector access, dcbz (128 bytes) or lwarx/stwcx. uses: saved, and its final bytes hashed at the end
inline uint8_t *Raw(uint32_t ea) { Tick(); ea &= kMask; Touch(ea); Touch(ea + 64); Touch(ea + 127); return g->base + ea; }
void Leave(PPCContext &ctx, uint32_t target);
}  // namespace dt
// tools/ro_loads.py (-DREX_RO_CONSTANTS_CHECK) and vec_splats.py (-DREX_VEC_SPLATS_CHECK): a proof that does not hold here
inline uint32_t RexRoMismatch(uint32_t computed, uint32_t constant) { ::dt::Mix(uint64_t(computed) << 32 | constant, 0xBAD0); return computed; }
namespace rex::ppc { inline void RexSplatMismatch(const char *) { ::dt::Mix(0, 0xBAD1); } }
#undef REX_RAW_ADDR
#undef REX_PREFETCH
#undef REX_LOAD_U8
#undef REX_LOAD_U16
#undef REX_LOAD_U32
#undef REX_LOAD_U64
#undef REX_STORE_U8
#undef REX_STORE_U16
#undef REX_STORE_U32
#undef REX_STORE_U64
#undef REX_MM_LOAD_U16
#undef REX_MM_LOAD_U32
#undef REX_MM_STORE_U32
#undef REX_CALL_INDIRECT_FUNC
#undef REX_QUERY_TIMEBASE
#undef REX_CHECK_GLOBAL_LOCK
#undef REX_ENTER_GLOBAL_LOCK
#undef REX_LEAVE_GLOBAL_LOCK
#undef REX_UNIMPLEMENTED
#undef REX_FUNC_PROLOGUE
#undef ppc_setjmp
#undef REX_CARD
#define REX_CARD(ea) ((void)::dt::Mix(uint32_t(ea) >> 12, 102))  // the store cards (tools/store_cards.py), outside the window's saved lines
#define REX_RAW_ADDR(x) (::dt::Raw((uint32_t)(x)))
#define REX_PREFETCH(x, w) ((void)0)
#define REX_LOAD_U8(x) (*(volatile uint8_t *)::dt::Load((uint32_t)(x)))
#define REX_LOAD_U16(x) __builtin_bswap16(*(volatile uint16_t *)::dt::Load((uint32_t)(x)))
#define REX_LOAD_U32(x) __builtin_bswap32(*(volatile uint32_t *)::dt::Load((uint32_t)(x)))
#define REX_LOAD_U64(x) __builtin_bswap64(*(volatile uint64_t *)::dt::Load((uint32_t)(x)))
#define DT_STORE(T, B, x, y) do { const T dt_v_ = (T)(y); *(volatile T *)::dt::Store((uint32_t)(x), sizeof(T), dt_v_) = B(dt_v_); } while (0)
#define REX_STORE_U8(x, y) DT_STORE(uint8_t, , x, y)
#define REX_STORE_U16(x, y) DT_STORE(uint16_t, __builtin_bswap16, x, y)
#define REX_STORE_U32(x, y) DT_STORE(uint32_t, __builtin_bswap32, x, y)
#define REX_STORE_U64(x, y) DT_STORE(uint64_t, __builtin_bswap64, x, y)
#define REX_MM_LOAD_U16(x) REX_LOAD_U16(x)
#define REX_MM_LOAD_U32(x) REX_LOAD_U32(x)
#define REX_MM_STORE_U32(x, y) REX_STORE_U32(x, y)
#define REX_CALL_INDIRECT_FUNC(x) ::dt::Leave(ctx, (uint32_t)(x))
#define REX_QUERY_TIMEBASE() (uint64_t(::dt::g->ticks) * 77)
#define REX_CHECK_GLOBAL_LOCK() 0x9030
// tools/ro_loads.py: both sides get the constant itself, as the window holds random words where the game has its constants, and
// float_modes.py counts on their values. The address is still checked with -DREX_RO_CONSTANTS_CHECK.
#ifdef REX_RO_F32
#undef REX_RO_F32
#undef REX_RO_U8
#undef REX_RO_U16
#undef REX_RO_U32
#undef REX_RO_U64
#undef REX_RO_V128
#if defined(REX_RO_CONSTANTS_CHECK)
#define DT_RO_EA(e, a) REX_RO_AT(e, a)
#else
#define DT_RO_EA(e, a) (e)
#endif
#define REX_RO_F32(e, a, v) (::dt::Load(DT_RO_EA(e, a)), std::bit_cast<float>(uint32_t(v)))
#define REX_RO_U8(e, a, v) (::dt::Load(DT_RO_EA(e, a)), uint8_t(v))
#define REX_RO_U16(e, a, v) (::dt::Load(DT_RO_EA(e, a)), uint16_t(v))
#define REX_RO_U32(e, a, v) (::dt::Load(DT_RO_EA(e, a)), uint32_t(v))
#define REX_RO_U64(e, a, v) (::dt::Load(DT_RO_EA(e, a)), uint64_t(v))
#define REX_RO_V128(e, a, hi, lo) (::dt::Load(DT_RO_EA(e, a)), simde_mm_set_epi64x(int64_t(hi), int64_t(lo)))
#endif
#define REX_ENTER_GLOBAL_LOCK() ((void)0)
#define REX_LEAVE_GLOBAL_LOCK() ((void)0)
#define REX_UNIMPLEMENTED(addr, opcode) ::dt::Abort()
#define REX_FUNC_PROLOGUE() ((void)0)
#define ppc_setjmp(x) 0
#define ppc_longjmp(x, y) ::dt::Abort()
#define ppc_trap(ctx, base, t) ::dt::Mix(0x7A9 + (t))
#define goto if (::dt::Tick()) {} else goto
// a tree generated with args_in_registers_poison: what a direct call may leave undefined in ctx is made recognisable
namespace dt {
constexpr uint64_t kPoison = 0x7FF4DEAD5A5A5A50ull;  // (as a double: a signalling NaN)
inline void Poison(PPCContext &c, uint32_t mask) {
  PPCRegister *const r[25] = {&c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10, &c.f1, &c.f2, &c.f3, &c.f4, &c.f5, &c.f6, &c.f7, &c.f8,
                              &c.f9, &c.f10, &c.f11, &c.f12, &c.f13, &c.r0, &c.r11, &c.r12, &c.f0};
  for (int i = 0; i < 25; ++i) if (mask >> i & 1) r[i]->u64 = kPoison;
  if (mask >> 25 & 1) c.lr = kPoison;
}
}  // namespace dt
#define ME_ARGS_POISON(mask) ::dt::Poison(ctx, mask)
template <class... R> inline void DtPoisonLocals(R &...r) { ((r.u64 = ::dt::kPoison), ...); }  // poison_locals.py
#define ME_LOCAL_POISON(...) DtPoisonLocals(__VA_ARGS__)
#define ME_AFTER_POISON(mask) ::dt::Poison(ctx, mask)
#define ME_AFTER_CALL_POISON(mask) ::dt::Poison(ctx, mask)  // in a function that keeps the old ABI
