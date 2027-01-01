#include "harness.h"
#define FNXF_XIII_AUDIO_PCM_SCALE kPcmScale
#define FNXF_XIII_AUDIO_ONE kOneAt
#define FNXF_XIII_AUDIO_COUNT_REDO() (++g_redo)
unsigned g_redo;
#include "../../app/src/cpu/fnxf_xiii_native_audio_fast.h"
namespace na = fnxf_xiii::native_audio;
void Before7260(PPCContext &c, uint8_t *b) { na::FilterMono(c, b); }
void Before7178(PPCContext &c, uint8_t *b) { na::FilterInterleaved(c, b); }
void Native7260(PPCContext &c, uint8_t *b) { na::FilterMono(c, b, na::fast::MonoBlocks{}); }
void Native7178(PPCContext &c, uint8_t *b) { na::FilterInterleaved(c, b, na::fast::InterleavedBlocks{}); }
void Native7310(PPCContext &c, uint8_t *b) { na::fast::FilterStereo(c, b); }
void Native49D8(PPCContext &c, uint8_t *b) { na::fast::ResampleStereo16(c, b); }
void NativeFF28(PPCContext &c, uint8_t *b) { na::fast::Mix2To6(c, b); }
void NativeFA90(PPCContext &c, uint8_t *b) { na::fast::Mix(c, b); }
