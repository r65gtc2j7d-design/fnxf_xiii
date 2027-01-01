// perf/exact-cpu (2026-12-29): whether the samples of a 2x target read through a plain 2D view (as Renut reads them) are the
// same with the GPU's compression of the target (fnxf_xiii_deko3d_ms_compression) as without. On the console only:
//   python tools/test_ms_compression_switch.py     makes out/ms_test/ms_test.nro
// Result in sdmc:/switch/ms_test.txt: per choice, the bytes of colour and the depths that differ, after a first set of
// triangles and after a second one drawn on top without a clear, and the GPU time of drawing and reading.
#include <switch.h>
#include <deko3d.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ms_shaders.h"  // kScene, kPaint, kQuad, kFetch, kFetchStencil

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

struct Target {
  DkImage image;
  DkMemBlock block;
  DkImageView view;
  void Make(DkImageType type, DkImageFormat format, uint32_t w, uint32_t h, uint32_t flags) {
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, device);
    m.type = type;
    m.format = format;
    m.msMode = type == DkImageType_2DMS ? DkMsMode_2x : DkMsMode_1x;
    m.dimensions[0] = w;
    m.dimensions[1] = h;
    m.flags = flags;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &m);
    block = Block(uint32_t(dkImageLayoutGetSize(&layout)), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    dkImageInitialize(&image, &layout, block, 0);
    dkImageViewDefaults(&view, &image);
  }
};

static constexpr int kPasses = 8;       // the time is of this many
static constexpr uint32_t kFirst = 700, kSecond = 200;  // triangles

struct Choice {
  const char *name;
  bool colour, depth, written_out;
};
static constexpr Choice kChoices[] = {{"none", false, false, false},          {"none again", false, false, false},
                                      {"colour (1)", true, false, false},     {"depth (2)", false, true, false},
                                      {"depth written out (6)", false, true, true}, {"both (3)", true, true, false},
                                      {"both, depth written out (7)", true, true, true}};

static DkShader scene_vs, scene_fs, quad_vs, fetch_fs, stencil_fs;

static void State(bool scene, bool blend, uint32_t w, uint32_t h) {
  DkViewport viewport = {0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
  DkScissor scissor = {0, 0, w, h};
  dkCmdBufSetViewports(cmd, 0, &viewport, 1);
  dkCmdBufSetScissors(cmd, 0, &scissor, 1);
  DkRasterizerState raster;
  dkRasterizerStateDefaults(&raster);
  raster.cullMode = DkFace_None;
  dkCmdBufBindRasterizerState(cmd, &raster);
  DkMultisampleState ms;
  dkMultisampleStateDefaults(&ms);
  ms.mode = ms.rasterizerMode = scene ? DkMsMode_2x : DkMsMode_1x;
  dkCmdBufBindMultisampleState(cmd, &ms);
  DkColorState colour;
  dkColorStateDefaults(&colour);
  dkColorStateSetBlendEnable(&colour, 0, blend);
  dkCmdBufBindColorState(cmd, &colour);
  DkBlendState blending;
  dkBlendStateDefaults(&blending);
  dkCmdBufBindBlendStates(cmd, 0, &blending, 1);
  DkColorWriteState writes;
  dkColorWriteStateDefaults(&writes);
  dkCmdBufBindColorWriteState(cmd, &writes);
  DkDepthStencilState depth;
  dkDepthStencilStateDefaults(&depth);
  depth.depthTestEnable = scene;
  depth.depthWriteEnable = scene && !blend;
  depth.depthCompareOp = DkCompareOp_Lequal;
  depth.stencilTestEnable = scene;
  depth.stencilFrontPassOp = depth.stencilBackPassOp = blend ? DkStencilOp_Invert : DkStencilOp_IncrWrap;
  depth.stencilFrontDepthFailOp = depth.stencilBackDepthFailOp = DkStencilOp_DecrWrap;
  depth.stencilFrontCompareOp = depth.stencilBackCompareOp = DkCompareOp_Always;
  dkCmdBufBindDepthStencilState(cmd, &depth);
  const DkShader *shaders[] = {scene ? &scene_vs : &quad_vs, scene ? &scene_fs : &fetch_fs};
  dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
}

static void Triangles(const Target &colour, const Target &depth, uint32_t from, uint32_t count, uint32_t w, uint32_t h) {
  const DkImageView *targets[] = {&colour.view};
  dkCmdBufBindRenderTargets(cmd, targets, 1, &depth.view);
  // opaque ones, then blended ones: alternately, 50 at a time
  for (uint32_t i = 0; i < count; i += 50) {
    State(true, (i / 50) & 1, w, h);
    dkCmdBufDraw(cmd, DkPrimitive_Triangles, 150, 1, (from + i) * 3, 0);
  }
}

static void ReadSamples(const Choice &c, const Target &colour, const Target &depth, const Target &colour_out, const Target &depth_out,
                        const Target &stencil_out, const Target &resolved_out, uint32_t w, uint32_t h) {
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  if (c.written_out) {
    dkCmdBufBindRenderTargets(cmd, nullptr, 0, &depth.view);
    dkCmdBufResolveDepthValues(cmd);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  }
  State(false, false, w * 2, h);
  const Target *outs[] = {&colour_out, &depth_out, &stencil_out};
  for (int k = 0; k < 3; ++k) {
    if (k == 2) {
      const DkShader *shaders[] = {&quad_vs, &stencil_fs};
      dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
    }
    const DkImageView *targets[] = {&outs[k]->view};
    dkCmdBufBindRenderTargets(cmd, targets, 1, nullptr);
    dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(k, 0));
    dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
  }
  dkCmdBufResolveImage(cmd, &colour.view, &resolved_out.view);  // the 2D engine's mean of the two samples
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
}

static void Test(uint32_t w, uint32_t h, DkImageFormat depth_format, DkImageFormat colour_format, const char *name) {
  fprintf(out, "%ux%u, %s, %s\n", w, h, name, depth_format == DkImageFormat_Z24S8 ? "Z24S8" : "ZF32_X24S8");
  const uint32_t samples = w * 2 * h, bytes = samples * 8;
  DkMemBlock back = Block(bytes * 7, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);  // colour, depth, stencil; twice
  uint8_t *want = static_cast<uint8_t *>(malloc(bytes * 7));
  uint8_t *d = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(data_mem));
  const DkGpuAddr gpu = dkMemBlockGetGpuAddr(data_mem);
  volatile uint64_t *stamps = reinterpret_cast<volatile uint64_t *>(d + 512);
  Target colour_out, depth_out, stencil_out, resolved_out;
  colour_out.Make(DkImageType_2D, colour_format, w * 2, h, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
  depth_out.Make(DkImageType_2D, DkImageFormat_R32_Float, w * 2, h, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
  stencil_out.Make(DkImageType_2D, DkImageFormat_R32_Uint, w * 2, h, DkImageFlags_UsageRender);
  resolved_out.Make(DkImageType_2D, colour_format, w, h, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
  bool first = true;
  for (const Choice &c : kChoices) {
    Target colour, depth;
    colour.Make(DkImageType_2DMS, colour_format, w, h,
                DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | (c.colour ? DkImageFlags_HwCompression : 0));
    depth.Make(DkImageType_2DMS, depth_format, w, h, DkImageFlags_UsageRender | (c.depth ? DkImageFlags_HwCompression : 0));
    DkImageView stencil_view = depth.view;
    stencil_view.dsSource = DkDsSource_Stencil;
    const DkImageView *sources[] = {&colour.view, &depth.view, &stencil_view};
    for (int k = 0; k < 3; ++k) {
      DkImageDescriptor desc;
      dkImageDescriptorInitialize(&desc, sources[k], false, true);
      memcpy(d + k * sizeof(desc), &desc, sizeof(desc));
    }
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    DkSamplerDescriptor sampler_desc;
    dkSamplerDescriptorInitialize(&sampler_desc, &sampler);
    memcpy(d + 256, &sampler_desc, sizeof(sampler_desc));
    dkCmdBufBindImageDescriptorSet(cmd, gpu, 3);
    dkCmdBufBindSamplerDescriptorSet(cmd, gpu + 256, 1);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    const DkImageRect rect = {0, 0, 0, w * 2, h, 1};
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 512);
    for (int pass = 0; pass <= kPasses; ++pass) {  // the last one is not timed: it is copied out
      const DkImageView *targets[] = {&colour.view};
      dkCmdBufBindRenderTargets(cmd, targets, 1, &depth.view);
      State(true, false, w, h);
      dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.1f, 0.2f, 0.3f, 0.4f);
      dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);
      for (int part = 0; part < 2; ++part) {
        Triangles(colour, depth, part ? kFirst : 0, part ? kSecond : kFirst, w, h);
        ReadSamples(c, colour, depth, colour_out, depth_out, stencil_out, resolved_out, w, h);
        if (pass == kPasses - 1 && part)
          dkCmdBufReportCounter(cmd, DkCounter_Timestamp, gpu + 528);
        if (pass == kPasses) {
          const Target *from[] = {&colour_out, &depth_out, &stencil_out};
          for (int k = 0; k < 3; ++k) {
            const DkCopyBuf to = {dkMemBlockGetGpuAddr(back) + (part * 3 + k) * bytes, 0, 0};
            dkCmdBufCopyImageToBuffer(cmd, &from[k]->view, &rect, &to, 0);
          }
          const DkImageRect half = {0, 0, 0, w, h, 1};
          const DkCopyBuf mean = {dkMemBlockGetGpuAddr(back) + 6 * bytes + part * (bytes / 2), 0, 0};
          dkCmdBufCopyImageToBuffer(cmd, &resolved_out.view, &half, &mean, 0);
          dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Image);
        }
      }
    }
    Run();
    dkMemBlockFlushCpuCache(back, 0, bytes * 7);
    const uint8_t *got = static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(back));
    if (first) {
      memcpy(want, got, bytes * 7);
      uint32_t drawn = 0, kinds = 0, stencils[256] = {}, used = 0;  // is there a picture at all?
      for (uint32_t i = 0; i < samples; ++i)
        used += stencils[reinterpret_cast<const uint32_t *>(want + 2 * bytes)[i] & 255]++ == 0;
      const uint32_t *p = reinterpret_cast<const uint32_t *>(want);
      for (uint32_t i = 1; i < samples; ++i) {
        drawn += p[i] != p[0];
        kinds += p[i] != p[i - 1];
      }
      fprintf(out, "  samples: %u, of another colour than the first %u, changes along the rows %u, depth of the middle %.4f, stencil values %u\n", samples,
              drawn, kinds, double(reinterpret_cast<const float *>(want + bytes)[samples / 2 + w]), used);
    }
    first = false;
    uint32_t differ[7] = {};  // the last one: the 2D engine's, both times
    for (int part = 0; part < 7; ++part)
      for (uint32_t i = 0; i < samples * 2; ++i)  // words of 4 bytes; a sample has one or two
        differ[part] += memcmp(got + part * bytes + i * 4, want + part * bytes + i * 4, 4) != 0;
    fprintf(out, "  %-28s %.4f ms; samples that differ: colour %u, depth %u, stencil %u; after more triangles: %u, %u, %u; 2D engine %u\n", c.name,
            double(dkTimestampToNs(stamps[3] - stamps[1])) / 1e6 / kPasses, differ[0], differ[1], differ[2], differ[3], differ[4], differ[5], differ[6]);
    fflush(out);
    dkMemBlockDestroy(colour.block);
    dkMemBlockDestroy(depth.block);
  }
  free(want);
  dkMemBlockDestroy(back);
  dkMemBlockDestroy(colour_out.block);
  dkMemBlockDestroy(depth_out.block);
  dkMemBlockDestroy(stencil_out.block);
  dkMemBlockDestroy(resolved_out.block);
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
  out = fopen("sdmc:/switch/ms_test.txt", "w");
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
  Load(scene_vs, kScene, sizeof(kScene));
  Load(scene_fs, kPaint, sizeof(kPaint));
  Load(quad_vs, kQuad, sizeof(kQuad));
  Load(fetch_fs, kFetch, sizeof(kFetch));
  Load(stencil_fs, kFetchStencil, sizeof(kFetchStencil));
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_RGBA8_Unorm, "RGBA8");
  Test(1024, 576, DkImageFormat_Z24S8, DkImageFormat_RGBA8_Unorm, "RGBA8");
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_RGB10A2_Unorm, "RGB10A2");
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_RG11B10_Float, "RG11B10F");
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_RGBA16_Float, "RGBA16F");
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_RG16_Float, "RG16F");
  Test(1024, 576, DkImageFormat_ZF32_X24S8, DkImageFormat_R32_Float, "R32F");
  dkQueueWaitIdle(queue);
  fprintf(out, "done\n");
  fclose(out);
  return 0;
}
