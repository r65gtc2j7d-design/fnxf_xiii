#pragma once
#include <rex/ppc.h>

#include <cstring>

constexpr uint32_t kPcmScale = 0x8500, kOneAt = 0x8504;
extern unsigned g_redo;
#define DECLARE(n)                          \
  void Original##n(PPCContext &, uint8_t *); \
  void Before##n(PPCContext &, uint8_t *);   \
  void Native##n(PPCContext &, uint8_t *);
DECLARE(7260) DECLARE(7310) DECLARE(7178) DECLARE(49D8) DECLARE(FF28) DECLARE(FA90)
