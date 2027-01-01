// perf/exact-cpu (2026-12-29): how the 2D engine rounds a 2x MSAA resolve of RGBA8 (dkCmdBufResolveImage, the game's
// scene colour), and which drawn resolve gives the same bytes. On the console only:
//   python tools/test_msaa_resolve_switch.py     makes out/resolve_test/resolve_test.nro
// Result in sdmc:/switch/resolve_test.txt: per picture size and candidate, the bytes that differ and the GPU time.
//
// Then the game's own two copies, sample 0 into one texture and sample 1 into another: one draw each, or one draw into both.
//
// The top left 256x256 pixels hold every pair of sample values in each channel; the rest is random.
#include <switch.h>
#include <deko3d.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "resolve_shaders.h"  // kVs, kCandidates[] {name, data, size}

static DkDevice device;
static DkQueue queue;
static DkCmdBuf cmd;
static DkMemBlock cmd_mem, code_mem, data_mem;
static uint32_t code_at = 0;
static FILE *out;

static DkMemBlock Block(uint32_t size, uint32_t flags) {
  DkMemBlockMaker m;
  dkMemBlockMakerDefaults(&m, device, (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1));
  m.flags = flags;
  return dkMemBlockCreate(&m);
}

static void Load(DkShader &shader, const unsigned char *data, uint32_t size) {
  memcpy(static_cast<uint8_t *>(dkMemBlockGetCpuAddr(code_mem)) + code_at, data, size);
  DkShaderMaker m;
  dkShaderMakerDefaults(&m, code_mem, code_at);
  dkShaderInitialize(&shader, &m);
  code_at = (code_at + size + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
}

static void Run() {
  dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmd));
  dkQueueWaitIdle(queue);
  dkCmdBufClear(cmd);
  dkCmdBufAddMemory(cmd, cmd_mem, 0, 256 * 1024);
}

struct Image {
  DkImage image;
  DkMemBlock block;
};

static uint32_t LayoutOf(DkImageLayout &layout, DkImageType type, uint32_t w, uint32_t h, uint32_t flags) {
  DkImageLayoutMaker m;
  dkImageLayoutMakerDefaults(&m, device);
  m.type = type;
  m.format = DkImageFormat_RGBA8_Unorm;
  m.msMode = type == DkImageType_2DMS ? DkMsMode_2x : DkMsMode_1x;
  m.dimensions[0] = w;
  m.dimensions[1] = h;
  m.flags = flags;
  dkImageLayoutInitialize(&layout, &m);
  return uint32_t(dkImageLayoutGetSize(&layout));
}

static constexpr int kRepeat = 32;

static double Timed(DkGpuAddr at, volatile uint64_t *stamps) {  // ms per repeat, from the two reports at 'at'
  (void)at;
  return double(dkTimestampToNs(stamps[3] - stamps[1])) / 1e6 / kRepeat;
}

static void Size(uint32_t w, uint32_t h) {
  const uint32_t render = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
  Image ms, alias, dest;
  DkImageLayout layout;
  uint32_t size = LayoutOf(layout, DkImageType_2DMS, w, h, render);
  DkImageLayout alias_layout;
  const uint32_t alias_size = LayoutOf(alias_layout, DkImageType_2D, w * 2, h, render);
  const uint32_t block_size = size > alias_size ? size : alias_size;
  ms.block = Block(block_size, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
  dkImageInitialize(&ms.image, &layout, ms.block, 0);
  dkImageInitialize(&alias.image, &alias_layout, ms.block, 0);
  size = LayoutOf(layout, DkImageType_2D, w, h, render | DkImageFlags_HwCompression);
  dest.block = Block(size, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
  dkImageInitialize(&dest.image, &layout, dest.block, 0);

  const uint32_t src_bytes = w * 2 * h * 4, dst_bytes = w * h * 4;
  DkMemBlock src = Block(src_bytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  DkMemBlock back = Block(dst_bytes, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
  uint8_t *p = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(src));
  uint32_t seed = 12345;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x, p += 8) {
      uint8_t v[8];
      if (x < 256 && y < 256) {
        const uint8_t a[4] = {uint8_t(x), uint8_t(y), uint8_t(255 - x), uint8_t(x)};
        const uint8_t b[4] = {uint8_t(y), uint8_t(x), uint8_t(y), uint8_t(255 - y)};
        memcpy(v, a, 4);
        memcpy(v + 4, b, 4);
      } else {
        for (uint8_t &c : v) {
          seed = seed * 1664525u + 1013904223u;
          c = uint8_t(seed >> 24);
        }
      }
      memcpy(p, v, 8);
    }

  DkImageView ms_view, alias_view, dest_view;
  dkImageViewDefaults(&ms_view, &ms.image);
  dkImageViewDefaults(&alias_view, &alias.image);
  dkImageViewDefaults(&dest_view, &dest.image);
  const DkImageRect src_rect = {0, 0, 0, w * 2, h, 1}, rect = {0, 0, 0, w, h, 1};
  const DkCopyBuf from = {dkMemBlockGetGpuAddr(src), 0, 0}, to = {dkMemBlockGetGpuAddr(back), 0, 0};

  // descriptors: the multisampled image as the 2D image of its samples (as the game's port reads it), linear sampler
  uint8_t *d = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(data_mem));
  DkImageDescriptor image_desc;
  dkImageDescriptorInitialize(&image_desc, &ms_view, false, true);
  memcpy(d, &image_desc, sizeof(image_desc));
  DkSampler sampler;
  dkSamplerDefaults(&sampler);
  sampler.minFilter = sampler.magFilter = DkFilter_Linear;
  sampler.wrapMode[0] = sampler.wrapMode[1] = sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
  DkSamplerDescriptor sampler_desc;
  dkSamplerDescriptorInitialize(&sampler_desc, &sampler);
  memcpy(d + 256, &sampler_desc, sizeof(sampler_desc));
  volatile uint64_t *stamps = reinterpret_cast<volatile uint64_t *>(d + 512);
  const DkGpuAddr gpu = dkMemBlockGetGpuAddr(data_mem);

  dkCmdBufCopyBufferToImage(cmd, &from, &alias_view, &src_rect, 0);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  Run();

  dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 512);
  for (int i = 0; i < kRepeat; ++i) {
    dkCmdBufResolveImage(cmd, &ms_view, &dest_view);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
  }
  dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 528);
  Run();
  const double engine_ms = Timed(gpu, stamps);
  dkCmdBufCopyImageToBuffer(cmd, &dest_view, &rect, &to, 0);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
  Run();
  uint8_t *want = static_cast<uint8_t *>(malloc(dst_bytes));
  dkMemBlockFlushCpuCache(back, 0, dst_bytes);
  memcpy(want, dkMemBlockGetCpuAddr(back), dst_bytes);

  // the rule behind it, over every pixel
  const uint8_t *s = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(src));
  uint32_t up = 0, down = 0, other = 0, odd = 0;
  for (uint32_t i = 0; i < w * h; ++i)
    for (int c = 0; c < 4; ++c) {
      const int sum = s[i * 8 + c] + s[i * 8 + 4 + c], got = want[i * 4 + c];
      odd += sum & 1;
      if (sum & 1) {
        if (got == (sum + 1) / 2) ++up;
        else if (got == sum / 2) ++down;
        else ++other;
      } else if (got != sum / 2)
        ++other;
    }
  fprintf(out, "%ux%u: 2D engine %.4f ms; odd sums %u: up %u, down %u; other %u\n", w, h, engine_ms, odd, up, down, other);
  fflush(out);

  DkViewport viewport = {0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
  DkScissor scissor = {0, 0, w, h};
  DkRasterizerState raster;
  DkColorState colour;
  DkColorWriteState writes;
  DkDepthStencilState depth;
  dkRasterizerStateDefaults(&raster);
  raster.cullMode = DkFace_None;
  dkColorStateDefaults(&colour);
  dkColorWriteStateDefaults(&writes);
  dkDepthStencilStateDefaults(&depth);
  depth.depthTestEnable = depth.depthWriteEnable = false;
  static DkShader vs, fs[8];
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    Load(vs, kVs, sizeof(kVs));
    for (int k = 0; k < kCandidateCount; ++k)
      Load(fs[k], kCandidates[k].data, kCandidates[k].size);
  }
  for (int k = 0; k < kCandidateCount; ++k) {
    dkCmdBufBindRenderTarget(cmd, &dest_view, nullptr);
    dkCmdBufSetViewports(cmd, 0, &viewport, 1);
    dkCmdBufSetScissors(cmd, 0, &scissor, 1);
    const DkShader *shaders[] = {&vs, &fs[k]};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
    dkCmdBufBindRasterizerState(cmd, &raster);
    dkCmdBufBindColorState(cmd, &colour);
    dkCmdBufBindColorWriteState(cmd, &writes);
    dkCmdBufBindDepthStencilState(cmd, &depth);
    dkCmdBufBindImageDescriptorSet(cmd, gpu, 1);
    dkCmdBufBindSamplerDescriptorSet(cmd, gpu + 256, 1);
    dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(0, 0));
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.3f, 0.3f, 0.3f, 0.3f);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 512);
    for (int i = 0; i < kRepeat; ++i) {
      dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
      dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 528);
    Run();
    const double ms_each = Timed(gpu, stamps);
    dkCmdBufCopyImageToBuffer(cmd, &dest_view, &rect, &to, 0);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    Run();
    dkMemBlockFlushCpuCache(back, 0, dst_bytes);
    const uint8_t *got = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(back));
    uint32_t differ = 0, worst = 0, first = ~0u;
    for (uint32_t i = 0; i < dst_bytes; ++i)
      if (got[i] != want[i]) {
        if (first == ~0u)
          first = i;
        ++differ;
        const uint32_t by = uint32_t(abs(int(got[i]) - int(want[i])));
        worst = by > worst ? by : worst;
      }
    fprintf(out, "  %-14s %.4f ms, %u of %u bytes differ, at most by %u", kCandidates[k].name, ms_each, differ, dst_bytes, worst);
    if (first != ~0u)
      fprintf(out, " (first: samples %u %u, engine %u, drawn %u)", s[first / 4 * 8 + first % 4], s[first / 4 * 8 + 4 + first % 4],
              want[first], got[first]);
    fprintf(out, "\n");
    fflush(out);
  }
  free(want);

  // sample 0 and sample 1, each into its texture: two draws, then one
  Image dest2;
  dest2.block = Block(size, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
  dkImageInitialize(&dest2.image, &layout, dest2.block, 0);
  DkImageView view2;
  dkImageViewDefaults(&view2, &dest2.image);
  static DkShader one[2], both;
  static bool pair_loaded = false;
  if (!pair_loaded) {
    pair_loaded = true;
    Load(one[0], k_sample0, sizeof(k_sample0));
    Load(one[1], k_sample1, sizeof(k_sample1));
    Load(both, k_samples, sizeof(k_samples));
  }
  for (int together = 0; together < 2; ++together) {
    dkCmdBufSetViewports(cmd, 0, &viewport, 1);
    dkCmdBufSetScissors(cmd, 0, &scissor, 1);
    dkCmdBufBindRasterizerState(cmd, &raster);
    dkCmdBufBindColorState(cmd, &colour);
    dkCmdBufBindColorWriteState(cmd, &writes);
    dkCmdBufBindDepthStencilState(cmd, &depth);
    dkCmdBufBindImageDescriptorSet(cmd, gpu, 1);
    dkCmdBufBindSamplerDescriptorSet(cmd, gpu + 256, 1);
    dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(0, 0));
    const DkImageView *targets[] = {&dest_view, &view2};
    dkCmdBufBindRenderTargets(cmd, targets, 2, nullptr);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.3f, 0.3f, 0.3f, 0.3f);
    dkCmdBufClearColorFloat(cmd, 1, DkColorMask_RGBA, 0.3f, 0.3f, 0.3f, 0.3f);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 512);
    for (int i = 0; i < kRepeat; ++i) {
      if (together) {
        const DkShader *shaders[] = {&vs, &both};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
        dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
        continue;
      }
      for (int k = 0; k < 2; ++k) {
        const DkShader *shaders[] = {&vs, &one[k]};
        dkCmdBufBindRenderTargets(cmd, &targets[k], 1, nullptr);
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
        dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      }
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 528);
    Run();
    const double ms_each = Timed(gpu, stamps);
    uint32_t differ = 0;
    for (int k = 0; k < 2; ++k) {
      dkCmdBufCopyImageToBuffer(cmd, targets[k], &rect, &to, 0);
      dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
      Run();
      dkMemBlockFlushCpuCache(back, 0, dst_bytes);
      const uint8_t *got = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(back));
      for (uint32_t i = 0; i < dst_bytes; ++i)
        differ += got[i] != s[i / 4 * 8 + k * 4 + i % 4];
    }
    fprintf(out, "  samples 0 and 1, %s: %.4f ms, %u bytes differ\n", together ? "one draw " : "two draws", ms_each, differ);
    fflush(out);
  }
  dkMemBlockDestroy(dest2.block);
  dkMemBlockDestroy(back);
  dkMemBlockDestroy(src);
  dkMemBlockDestroy(dest.block);
  dkMemBlockDestroy(ms.block);
}

static void Error(void *, const char *context, DkResult result, const char *message) {
  fprintf(out, "deko3d %s %d in %s: %s\n", result == DkResult_Success ? "warning" : "error", int(result), context,
          message ? message : "");
  fflush(out);
  if (result == DkResult_Success)
    return;
  fclose(out);
  exit(1);
}

int main() {
  out = fopen("sdmc:/switch/resolve_test.txt", "w");
  if (!out)
    return 1;
  if (R_SUCCEEDED(clkrstInitialize())) {
    ClkrstSession session;
    u32 hz = 0;
    if (R_SUCCEEDED(clkrstOpenSession(&session, PcvModuleId_GPU, 3))) {
      clkrstGetClockRate(&session, &hz);
      clkrstCloseSession(&session);
    }
    clkrstExit();
    fprintf(out, "GPU %.1f MHz\n", hz / 1e6);
  }
  DkDeviceMaker dm;
  dkDeviceMakerDefaults(&dm);
  dm.cbDebug = Error;
  device = dkDeviceCreate(&dm);
  DkQueueMaker qm;
  dkQueueMakerDefaults(&qm, device);
  qm.flags = DkQueueFlags_Graphics | DkQueueFlags_Compute;
  queue = dkQueueCreate(&qm);
  cmd_mem = Block(256 * 1024, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  code_mem = Block(128 * 1024, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
  data_mem = Block(4096, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  DkCmdBufMaker cm;
  dkCmdBufMakerDefaults(&cm, device);
  cmd = dkCmdBufCreate(&cm);
  dkCmdBufAddMemory(cmd, cmd_mem, 0, 256 * 1024);
  Size(1024, 576);
  Size(1280, 720);
  Size(864, 486);
  Size(1920, 1080);
  dkQueueWaitIdle(queue);
  fprintf(out, "done\n");
  fclose(out);
  return 0;
}
