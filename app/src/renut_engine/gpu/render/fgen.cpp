// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation): fgen.h. Two small passes: the scene's motion at half the output's
// size, which also writes each surface where it is half way (fgen_motion_ps, g.half), and what the image half way between
// the last frame and this one is made of (fgen_aim_ps, half size too); at the present fgen_mix_ps draws it straight into a back
// buffer. (Version 39 also had a complete version, with the motion seen in the pictures: it did not hold the game's 30
// images a second.) The interface is found as AMD's
// FidelityFX frame interpolation finds it: where the picture shown differs from the one kept before it was drawn.
#include "renut_engine/gpu/render/fgen.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <memory>

#include <rex/ab_trial.h>
#include <rex/cvar.h>

#include <plume_deko3d.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"

REXCVAR_DEFINE_INT32(fnxf_xiii_frame_generation, 0, "Game/Enhancements",
                     "A generated image shown between two of the game's (30 images a second drawn, 60 shown): 0 off, 1 from "
                     "the game's motion vectors. Only with a frame interval of 2; adds about one refresh of delay")
    .range(0, 1);
REXCVAR_DEFINE_BOOL(fnxf_xiii_frame_generation_ready, false, "Game/Enhancements",
                    "The start makes the scene's shaders with their motion vectors, so that fnxf_xiii_frame_generation can be turned "
                    "on in play")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_frame_generation_steady, 7, "Game/Enhancements",
                     "fnxf_xiii_frame_generation: against a background that shimmers as the camera turns: + 1 what has no motion "
                     "of its own (the sky, what has just come into view) moves with the camera, and a mesh drawn many times finds each copy's own last place, + 2 the generated image as "
                     "sharp as the game's: its detail from one frame, not the mean of two, + 4 no thin line around what is near")
    .range(0, 7);
REXCVAR_DEFINE_BOOL(fnxf_xiii_frame_generation_still, true, "Game/Enhancements",
                    "fnxf_xiii_frame_generation: a draw that stands still between two frames, or that writes no motion (effects), is "
                    "drawn without its shaders' motion part: its motion is the camera's, known already. The same images");
REXCVAR_DEFINE_BOOL(fnxf_xiii_frame_generation_gather, true, "Game/Enhancements",
                    "fnxf_xiii_frame_generation: the distances beside a pixel read four at a time. The same images");
REXCVAR_DEFINE_INT32(fnxf_xiii_present_ready, 1, "Game/Enhancements",
                     "fnxf_xiii_frame_generation: each image is given to the display once the GPU has finished it, not two at a time "
                     "ahead of it (0 as before; 2 a diagnostic: the two ways in turn, 10 s each)")
    .range(0, 2);
REXCVAR_DEFINE_BOOL(fnxf_xiii_diag_shown, false, "Game/Diagnostics",
                    "Diagnostic: a [shown] line every 10 s: how many refreshes each image stayed on screen, from the fences of "
                    "the buffers the display gives back")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_diag_frame_generation, 0, "Game/Diagnostics",
                     "fnxf_xiii_frame_generation: 1 the generated images in green, red where no surface was found, blue where "
                     "the pictures' own motion is taken, magenta where the camera's; 2 the game's images are not shown after a generated one (for "
                     "captures); 3 the motion pass's parts one after the other, for the GPU profile; 4 as 2, and what no draw gave a "
                     "motion, not even none, jumps aside")
    .range(0, 4);

#if defined(PLUME_DEKO3D)
#include "host_shaders/fgen_aim_ps.deko3d.h"
#include "host_shaders/fgen_keep_ps.deko3d.h"
#include "host_shaders/fgen_mix_ps.deko3d.h"
#include "host_shaders/fgen_motion_ps.deko3d.h"

#if defined(__SWITCH__)
extern "C" void RexSwitchPresentShown(unsigned *bins, unsigned *unsure);  // sdk/src/ui/switch_perf.cpp
#endif

namespace renut::gpu::fgen {
namespace {

constexpr plume::RenderFormat kMotionFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
constexpr plume::RenderFormat kBackFormat = plume::RenderFormat::B8G8R8A8_UNORM;  // video.cpp's kSwapChainFormat

struct Target {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t slot = kInvalidDescriptor;
  uint32_t width = 0, height = 0;
};

constexpr uint32_t kHalfSlot = 13;  // the shaders' g_Half

struct Kept {
  Target picture, motion;
  uint64_t present = 0;  // the present it was kept for (from 1; 0: none)
  bool cut = false;
};

struct State {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> keep_ps, motion_ps, aim_ps, mix_ps;
  std::unique_ptr<plume::RenderPipeline> keep_pipeline, motion_pipeline, aim_pipeline, mix_pipeline;
  Kept kept[2];
  Target aim;
  // A word for each pixel of the motion pass, twice: the frame writes one half and empties the other, the next one's.
  std::unique_ptr<plume::RenderBuffer> half;
  uint32_t half_bytes = 0, half_words = 0;
  bool second = false;
  uint64_t aimed = 0;  // the present 'aim' is for
  uint32_t cur = 0;
  uint32_t width = 0, height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  uint32_t motion_slot = kInvalidDescriptor;
  const plume::RenderTexture *motion_in = nullptr;
  std::unique_ptr<plume::RenderTextureView> motion_view;
  uint64_t motion_key = 0;  // its size and samples
  uint64_t present = 1;  // the one the frame being recorded goes to
  // The log's counts.
  uint32_t presents = 0, generated = 0, no_picture = 0, first = 0, cuts = 0, copies = 0;
  std::chrono::steady_clock::time_point report{};
  bool other_way = false;  // fnxf_xiii_present_ready 2
};
State g;

bool Fail(const char *what) {
  g.failed = true;
  RGPU_WARN("[fgen] {} could not be made: no generated images", what);
  return false;
}

void Release(Target &t) {
  if (t.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.slot);
  if (t.framebuffer)
    Video::RetireLocked(std::move(t.framebuffer));
  if (t.view)
    Video::RetireLocked(std::move(t.view));
  if (t.texture)
    Video::RetireLocked(std::move(t.texture));
  t = Target();
}

bool Make(VideoState &s, Target &t, uint32_t w, uint32_t h, plume::RenderFormat format, const char *name) {
  Release(t);
  t.texture = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(w, h, format));
  if (!t.texture)
    return false;
  t.texture->setName(name);
  t.view = t.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  const plume::RenderTexture *targets[] = {t.texture.get()};
  t.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(targets, 1));
  t.slot = t.view && t.framebuffer ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
  if (t.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(t.slot, t.texture.get(), t.view.get());
  t.width = w;
  t.height = h;
  return true;
}

std::unique_ptr<plume::RenderPipeline> Pipeline(VideoState &s, plume::RenderShader *ps, plume::RenderFormat format,
                                                const char *name) {
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = ps;
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  auto pipeline = s.device->createGraphicsPipeline(desc);
  if (pipeline)
    pipeline->setName(name);
  return pipeline;
}

bool Prepare(VideoState &s, uint32_t w, uint32_t h, plume::RenderFormat format) {
  if (g.failed)
    return false;
  if (!g.mix_pipeline) {
    if (!s.present_vs || !s.utility_layout)
      return false;
    g.motion_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fgen_motion_ps), "fgen_motion_ps");
    g.keep_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fgen_keep_ps), "fgen_keep_ps");
    g.aim_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fgen_aim_ps), "fgen_aim_ps");
    g.mix_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fgen_mix_ps), "fgen_mix_ps");
    if (!g.motion_ps || !g.keep_ps || !g.aim_ps || !g.mix_ps)
      return Fail("a shader");
    g.motion_pipeline = Pipeline(s, g.motion_ps.get(), kMotionFormat, "fgen motion");
    g.aim_pipeline = Pipeline(s, g.aim_ps.get(), kMotionFormat, "fgen aim");
    g.mix_pipeline = Pipeline(s, g.mix_ps.get(), kBackFormat, "fgen mix");
    if (!g.motion_pipeline || !g.aim_pipeline || !g.mix_pipeline)
      return Fail("a pipeline");
  }
  if (g.width == w && g.height == h && g.format == format)
    return true;
  for (Kept &k : g.kept) {
    k.present = 0;
    if (!Make(s, k.picture, w, h, format, "fgen picture") ||
        !Make(s, k.motion, (w + 1) / 2, (h + 1) / 2, kMotionFormat, "fgen motion"))
      return Fail("a texture");
  }
  g.keep_pipeline = Pipeline(s, g.keep_ps.get(), format, "fgen keep");
  if (!g.keep_pipeline)
    return Fail("a pipeline");
  if (!Make(s, g.aim, (w + 1) / 2, (h + 1) / 2, kMotionFormat, "fgen aim"))
    return Fail("a texture");
  if (g.half)
    Video::RetireLocked(std::move(g.half));
  g.half_words = g.aim.width * g.aim.height;
  g.half_bytes = g.half_words * 8;
  g.half = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(
      g.half_bytes, StorageBufferFlags() | AddressableBufferFlags()));
  if (!g.half || !g.half->getDeviceAddress())
    return Fail("a buffer");
  g.width = w;
  g.height = h;
  g.format = format;
  RGPU_INFO("[fgen] images of {}x{}", w, h);
  return true;
}

void Pass(VideoState &s, plume::RenderCommandList *cmd, plume::RenderPipeline *pipeline, uint32_t w, uint32_t h,
          const UtilityPush &push) {
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setPipeline(pipeline);
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
}

void Into(plume::RenderCommandList *cmd, Target &t) {
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(t.framebuffer.get());
}
void Read(plume::RenderCommandList *cmd, Target &t) {
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::SHADER_READ));
}

}  // namespace

int Mode() { return IsDeko3D() ? REXCVAR_GET(fnxf_xiii_frame_generation) : 0; }

bool Ready() {
  static const bool ready = IsDeko3D() && REXCVAR_GET(fnxf_xiii_frame_generation_ready);
  return ready;
}

bool Steady() { return (REXCVAR_GET(fnxf_xiii_frame_generation_steady) & 1) != 0; }

bool InRun() {
  return Ready() && Mode() != 0;
}

bool CaptureLocked(VideoState &s, HostSurface *picture, const Fsr3SceneInputs &scene) {
  if (!Mode() || !InRun() || !picture || !picture->texture || picture->depth || !scene.motion || !scene.depth ||
      !scene.depth->texture || !scene.width || !scene.height || !s.command_list ||
      picture->samples != plume::RenderSampleCount::COUNT_1)
    return false;
  const uint32_t w = picture->scale.Size(picture->width), h = picture->scale.Size(picture->height);
  // The output's size only (a smaller one is scaled at the present, and the interface could not be told apart).
  if (w != s.swap_chain->getWidth() || h != s.swap_chain->getHeight() || !Prepare(s, w, h, picture->format))
    return false;
  const uint32_t depth_slot = SurfaceSampleSlotLocked(scene.depth);
  const uint32_t picture_slot = SurfaceSampleSlotLocked(picture);
  if (g.motion_slot == kInvalidDescriptor)
    g.motion_slot = Video::AllocateTextureSlotLocked();
  if (depth_slot == kInvalidDescriptor || picture_slot == kInvalidDescriptor ||
      g.motion_slot == kInvalidDescriptor)
    return false;
  const uint64_t key = uint64_t(scene.max_width) << 40 | uint64_t(scene.max_height) << 16 | uint64_t(scene.depth->samples);
  if (g.motion_in != scene.motion || g.motion_key != key) {
    auto view = scene.motion->createTextureView(plume::RenderTextureViewDesc::Texture2D(plume::RenderFormat::R16G16_FLOAT));
    if (!view)
      return false;
    Video::SetTextureSlotLocked(g.motion_slot, scene.motion, view.get());
    if (g.motion_view)
      Video::RetireLocked(std::move(g.motion_view));
    g.motion_view = std::move(view);
    g.motion_in = scene.motion;
    g.motion_key = key;
  }
  plume::RenderCommandList *cmd = s.command_list;
  static const uint32_t kLabel = gpu_profile::Label("fgen keep");
  gpu_profile::Mark(s, kLabel);
  // The finished picture twice in a frame: the later one, in the same place.
  if (g.kept[g.cur].present != g.present)
    g.cur ^= 1;
  Kept &k = g.kept[g.cur];
  k.present = 0;
  TransitionSurfaceLocked(picture, plume::RenderTextureLayout::SHADER_READ);
  Into(cmd, k.picture);
  UtilityPush keep{};
  keep.texture_index = picture_slot;
  Pass(s, cmd, g.keep_pipeline.get(), w, h, keep);
  TransitionSurfaceLocked(picture, plume::RenderTextureLayout::COLOR_WRITE);
  Read(cmd, k.picture);

  static const uint32_t kMotionLabel = gpu_profile::Label("fgen motion");
  // The profile's test: whole, without the motion read, one depth read, without g_Half, none of the three, no pass.
  static const uint32_t kPartLabels[6] = {
      gpu_profile::Label("fgen motion"),          gpu_profile::Label("fgen motion (no motion)"),
      gpu_profile::Label("fgen motion (1 depth)"), gpu_profile::Label("fgen motion (no words)"),
      gpu_profile::Label("fgen motion (bare)"),   gpu_profile::Label("fgen motion (no pass)")};
  constexpr uint32_t kPartBits[6] = {0, 1, 2, 4, 7, 7};
  const uint32_t part = REXCVAR_GET(fnxf_xiii_diag_frame_generation) == 3 ? uint32_t(g.present / 240 % 6) : 0u;
  gpu_profile::Mark(s, part ? kPartLabels[part] : kMotionLabel);
  // The game's own copy of the depth when there is one: the samples of a compressed depth are not written out again.
  const bool copy = scene.depth_copy_slot != UINT32_MAX;
  if (!copy)
    TransitionSurfaceLocked(scene.depth, plume::RenderTextureLayout::SHADER_READ);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(scene.motion, plume::RenderTextureLayout::SHADER_READ));
  g.second = !g.second;
  plume::Deko3DBindStorage(cmd, kHalfSlot, g.half->getDeviceAddress(), g.half_bytes);
  Into(cmd, k.motion);
  UtilityPush push{};
  push.scale[0] = float(scene.width);
  push.scale[1] = float(scene.height);
  push.translate[0] = scene.proj_a;
  push.translate[1] = scene.proj_b;
  push.texture_index = g.motion_slot;
  push.sampler_index = copy ? scene.depth_copy_slot : depth_slot;
  push.param0 = float(uint32_t(scene.depth->samples)) + (g.second ? 16.0f : 0.0f) + (copy ? 32.0f : 0.0f) + 64.0f * float(kPartBits[part]);
  g.copies += copy;
  push.param1 = float(w) * 0.5f;
  // The camera's motion for what has none (the shader's Camera block).
  struct {
    float motion[16];
    float on[4];
  } camera = {};
  constexpr uint32_t kCameraBytes = 256;
  std::memcpy(camera.motion, scene.camera_motion, sizeof(camera.motion));
  camera.on[0] = scene.camera && !scene.cut && Steady() ? 1.0f : 0.0f;
  UploadAllocation alloc = Video::UploadsLocked().AllocateWithRoom(kCameraBytes, kCameraBytes, 256);
  if (!alloc)
    return false;
  std::memset(alloc.cpu, 0, kCameraBytes);
  std::memcpy(alloc.cpu, &camera, sizeof(camera));
  plume::Deko3DBindUniform(cmd, 4, alloc.gpu_address, kCameraBytes);
  if (part != 5)
    Pass(s, cmd, g.motion_pipeline.get(), k.motion.width, k.motion.height, push);
  Read(cmd, k.motion);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderBufferBarrier(g.half.get(), plume::RenderBufferAccess::READ));
  k.cut = scene.cut;
  k.present = g.present;
  Kept &before = g.kept[g.cur ^ 1];
  if (before.present + 1 != g.present || k.cut)
    return true;
  static const uint32_t kAimLabel = gpu_profile::Label("fgen aim");
  gpu_profile::Mark(s, kAimLabel);
  // Laid out as fgen_aim_ps.glsl's.
  UtilityPush aim{};
  aim.scale[0] = std::bit_cast<float>(k.motion.slot);
  aim.scale[1] = std::bit_cast<float>(before.motion.slot);
  aim.translate[0] = std::bit_cast<float>((g.second ? g.half_words : 0u) | (REXCVAR_GET(fnxf_xiii_frame_generation_steady) & 4 ? 0x80000000u : 0u));
  aim.translate[1] = std::bit_cast<float>(0u);
  aim.texture_index = std::bit_cast<uint32_t>(float(w));
  aim.sampler_index = std::bit_cast<uint32_t>(float(h));
  aim.param0 = std::bit_cast<float>(REXCVAR_GET(fnxf_xiii_frame_generation_gather) && !RexAbFlipped(kRexAbFgenGather) ? 1u : 0u);
  aim.param1 = std::bit_cast<float>(0u);
  Into(cmd, g.aim);
  Pass(s, cmd, g.aim_pipeline.get(), g.aim.width, g.aim.height, aim);
  Read(cmd, g.aim);
  g.aimed = g.present;
  return true;
}

bool ReadyLocked(uint32_t out_w, uint32_t out_h) {
  if (!Mode() || !InRun() || g.failed || g.width != out_w || g.height != out_h)
    return false;
  const Kept &now = g.kept[g.cur], &before = g.kept[g.cur ^ 1];
  if (now.present != g.present) {
    ++g.no_picture;
    return false;
  }
  if (before.present + 1 != now.present) {
    ++g.first;
    return false;
  }
  if (now.cut) {
    ++g.cuts;
    return false;
  }
  if (g.aimed != g.present)
    return false;
  return true;
}

bool OnlyGenerated() { return REXCVAR_GET(fnxf_xiii_diag_frame_generation) == 2 || REXCVAR_GET(fnxf_xiii_diag_frame_generation) == 4; }

bool DrawLocked(VideoState &s, plume::RenderCommandList *cmd, uint32_t shown) {
  static const uint32_t kLabel = gpu_profile::Label("fgen image");
  gpu_profile::Mark(s, kLabel);
  const Kept &now = g.kept[g.cur], &before = g.kept[g.cur ^ 1];
  // Laid out as fgen_mix_ps.glsl's.
  UtilityPush push{};
  push.scale[0] = std::bit_cast<float>(g.aim.slot);
  push.scale[1] = std::bit_cast<float>(now.picture.slot);
  push.translate[0] = std::bit_cast<float>(before.picture.slot);
  push.translate[1] = std::bit_cast<float>(shown);
  push.texture_index = std::bit_cast<uint32_t>(1.0f / float(g.width));
  push.sampler_index = std::bit_cast<uint32_t>(1.0f / float(g.height));
  push.param0 = std::bit_cast<float>(uint32_t(REXCVAR_GET(fnxf_xiii_frame_generation_steady)));
  push.param1 = REXCVAR_GET(fnxf_xiii_diag_frame_generation) == 1 ? 1.0f : 0.0f;
  Pass(s, cmd, g.mix_pipeline.get(), g.width, g.height, push);
  return true;
}

int PresentKind(bool generated_image) {
  const int way = REXCVAR_GET(fnxf_xiii_present_ready);
  return (generated_image ? 1 : 2) + ((way == 1 || (way == 2 && g.other_way)) ? 4 : 0);
}

void NotePresentedLocked(bool generated) {
  ++g.present;
  if (!InRun())
    return;
  ++g.presents;
  g.generated += generated;
  const auto now = std::chrono::steady_clock::now();
  if (now - g.report < std::chrono::seconds(10))
    return;
  if (g.report != std::chrono::steady_clock::time_point{})
    RGPU_INFO("[fgen] {:.1f} s: {} images of the game, {} generated ({:.1f} shown a second); none for {} without a scene, "
              "{} first of a scene, {} cuts; {} with the game's depth copy",
              std::chrono::duration<double>(now - g.report).count(), g.presents, g.generated,
              double(g.presents + g.generated) / std::chrono::duration<double>(now - g.report).count(), g.no_picture,
              g.first, g.cuts, g.copies);
  g.report = now;
  g.presents = g.generated = g.no_picture = g.first = g.cuts = g.copies = 0;
  if (REXCVAR_GET(fnxf_xiii_diag_shown)) {
    unsigned n[2][3][4], unsure[2];
    RexSwitchPresentShown(&n[0][0][0], unsure);
    for (int w = 0; w < 2; ++w)
      RGPU_INFO("[shown] {}: refreshes on screen, 0 / 1 / 2 / more: generated {} / {} / {} / {}, the game's {} / {} / {} / {}, "
                "without generation {} / {} / {} / {}; not seen {}",
                w ? "given when finished" : "as before", n[w][1][0], n[w][1][1], n[w][1][2], n[w][1][3], n[w][2][0], n[w][2][1],
                n[w][2][2], n[w][2][3], n[w][0][0], n[w][0][1], n[w][0][2], n[w][0][3], unsure[w]);
  }
  g.other_way = !g.other_way;
}

}  // namespace renut::gpu::fgen

#else

namespace renut::gpu::fgen {
int Mode() { return 0; }
bool InRun() { return false; }
int PresentKind(bool) { return 0; }
bool Ready() { return false; }
bool Steady() { return false; }
bool CaptureLocked(VideoState &, HostSurface *, const Fsr3SceneInputs &) { return false; }
bool ReadyLocked(uint32_t, uint32_t) { return false; }
bool OnlyGenerated() { return false; }
bool DrawLocked(VideoState &, plume::RenderCommandList *, uint32_t) { return false; }
void NotePresentedLocked(bool) {}
}  // namespace renut::gpu::fgen

#endif
