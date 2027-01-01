// perf/exact-cpu (2026-12-29), diagnostic build only (build_switch.py --mem-sim): force-included in the recompiled game
// code; every access to the game's memory is shown to a model of the caches while the main thread records a frame
// (cpu/fnxf_xiii_mem_sim.cpp). It reads addresses only: the game's state is untouched.
#pragma once
#include "fnxf_xiii_pch.h"

extern "C" bool g_fnxf_mem_sim;  // recording, for one thread
extern "C" void FnxfMemSimAt(uint32_t ea, const char *function, uint32_t line);

#define FNXF_MEM_SIM(ea) \
  (__builtin_expect(g_fnxf_mem_sim, false) ? FnxfMemSimAt(uint32_t(ea), __func__, __LINE__) : (void)0)
#undef REX_PHYS_HOST_OFFSET
#define REX_PHYS_HOST_OFFSET(addr) (FNXF_MEM_SIM(addr), 0u)
#ifdef REX_ADDR_D
#undef REX_ADDR_D
#define REX_ADDR_D(r, d) (FNXF_MEM_SIM(uint32_t(r) + uint32_t(d)), base + (uint64_t)(u32)(r) + (int64_t)(d))
#endif
