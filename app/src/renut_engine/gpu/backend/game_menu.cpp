// perf/exact-cpu (2026-12-31): game_menu.h. The panel is an image the CPU draws when it changes (system font, prepass_screen.h
// RasterGlyphs), uploaded with a list of its own and blended by the popup's shader (backend/achievement_popup.cpp).
#include "renut_engine/gpu/backend/game_menu.h"

#include <plume_render_interface.h>

#if defined(PLUME_DEKO3D) && defined(__SWITCH__)

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <switch.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/nx_shaders/settings_menu.h"
#include "host_shaders/popup_ps.deko3d.h"

namespace renut::gpu::game_menu {
namespace {

constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
constexpr plume::RenderFormat kBackFormat = plume::RenderFormat::B8G8R8A8_UNORM;  // video.cpp's kSwapChainFormat

struct Panel {
  bool ready = false, failed = false;
  std::unique_ptr<plume::RenderShader> ps;
  std::unique_ptr<plume::RenderPipeline> pipeline;
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  std::unique_ptr<plume::RenderCommandList> list;
  std::unique_ptr<plume::RenderCommandFence> fence;
  uint32_t slot = kInvalidDescriptor;
  uint32_t width = 0, height = 0, version = 0, out_h = 0;
};
Panel g;

struct Face {
  int ascent = 0, descent = 0;
  std::map<uint32_t, renut::nxs::GlyphBitmap> glyphs;
};
std::map<int, Face> g_faces;  // by pixel height; the letters used so far

std::vector<uint32_t> Decode(std::string_view s) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const int more = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 0;
    uint32_t cp = more == 0 ? c : c & (0x3Fu >> more);
    for (int k = 1; k <= more && i + k < s.size(); ++k)
      cp = (cp << 6) | (uint8_t(s[i + k]) & 0x3Fu);
    out.push_back(cp);
    i += size_t(more) + 1;
  }
  return out;
}

Face &FaceWith(int px, const std::vector<uint32_t> &text) {
  Face &face = g_faces[px];
  std::vector<uint32_t> missing;
  for (uint32_t cp : text)
    if (!face.glyphs.count(cp) && std::find(missing.begin(), missing.end(), cp) == missing.end())
      missing.push_back(cp);
  if (missing.empty())
    return face;
  if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
    PlFontData font{};
    std::vector<renut::nxs::GlyphBitmap> made;
    if (R_SUCCEEDED(plGetSharedFontByType(&font, PlSharedFontType_Standard)) &&
        renut::nxs::RasterGlyphs(static_cast<const uint8_t *>(font.address), font.size, float(px), missing, face.ascent,
                                 face.descent, made))
      for (auto &m : made)
        face.glyphs[m.codepoint] = std::move(m);
    plExit();
  }
  for (uint32_t cp : missing)
    face.glyphs.try_emplace(cp);  // not in the font: nothing, and not asked for again
  return face;
}

int WidthOf(int px, std::string_view s) {
  const auto text = Decode(s);
  Face &face = FaceWith(px, text);
  int w = 0;
  for (uint32_t cp : text)
    w += face.glyphs[cp].advance;
  return w;
}

struct Canvas {
  int w = 0, h = 0;
  std::vector<uint8_t> rgba;  // straight alpha
  void Fill(int x0, int y0, int x1, int y1, uint32_t rgb, uint8_t alpha) {
    for (int y = std::max(y0, 0); y < std::min(y1, h); ++y)
      for (int x = std::max(x0, 0); x < std::min(x1, w); ++x) {
        uint8_t *p = &rgba[(size_t(y) * w + x) * 4];
        p[0] = uint8_t(rgb >> 16), p[1] = uint8_t(rgb >> 8), p[2] = uint8_t(rgb), p[3] = alpha;
      }
  }
  void Text(int px, int x, int y, std::string_view s, uint32_t rgb) {
    const auto text = Decode(s);
    Face &face = FaceWith(px, text);
    const int c[3] = {int(rgb >> 16) & 255, int(rgb >> 8) & 255, int(rgb) & 255};
    for (uint32_t cp : text) {
      const renut::nxs::GlyphBitmap &b = face.glyphs[cp];
      for (int j = 0; j < b.h; ++j)
        for (int i = 0; i < b.w; ++i) {
          const int dx = x + b.x + i, dy = y + face.ascent + b.y + j, a = b.coverage[size_t(j) * b.w + i];
          if (!a || dx < 0 || dy < 0 || dx >= w || dy >= h)
            continue;
          uint8_t *p = &rgba[(size_t(dy) * w + dx) * 4];
          for (int k = 0; k < 3; ++k)
            p[k] = uint8_t((p[k] * (255 - a) + c[k] * a) / 255);
          p[3] = uint8_t(p[3] + (255 - p[3]) * a / 255);
        }
      x += b.advance;
    }
  }
};

std::vector<std::string> Wrap(int px, const std::string &s, int width) {
  std::vector<std::string> lines;
  std::string line;
  for (size_t i = 0; i < s.size();) {
    if (s[i] == '\n') {
      lines.push_back(line);
      line.clear();
      ++i;
      continue;
    }
    size_t end = s.find_first_of(" \n", i);
    if (end == std::string::npos)
      end = s.size();
    const std::string word = s.substr(i, end - i);
    const std::string longer = line.empty() ? word : line + " " + word;
    if (!line.empty() && WidthOf(px, longer) > width) {
      lines.push_back(line);
      line = word;
    } else {
      line = longer;
    }
    i = end < s.size() && s[end] == ' ' ? end + 1 : end;
  }
  if (!line.empty())
    lines.push_back(line);
  return lines;
}

Canvas Compose(const renut::nxs::MenuText &m, uint32_t out_h) {
  const float k = float(out_h) / 720.0f;
  const auto S = [k](float v) { return int(std::lround(v * k)); };
  Canvas c;
  c.w = S(660);
  const int pad = S(26), inner = c.w - 2 * pad, title = S(30), row = S(25), small = S(19);
  const int row_h = S(38), small_h = S(25);
  const auto note = Wrap(small, m.note, inner), footer = Wrap(small, m.footer, inner);
  const int note_lines = std::max<int>(int(note.size()), 5);  // the panel keeps its height from one row to the next
  c.h = pad + S(48) + row_h * int(m.rows.size()) + S(14) + small_h * note_lines + S(12) + small_h * int(footer.size()) + pad;
  c.h = std::min(c.h, int(out_h) - S(20));
  c.rgba.assign(size_t(c.w) * c.h * 4, 0);
  c.Fill(0, 0, c.w, c.h, 0x0A1020, 218);
  c.Fill(0, 0, S(4), c.h, 0x6FB7E8, 255);
  int y = pad - S(6);
  c.Text(title, pad, y, m.title, 0xFFFFFF);
  y += S(48);
  for (int i = 0; i < int(m.rows.size()); ++i, y += row_h) {
    const auto &r = m.rows[size_t(i)];
    const bool on = i == m.selected;
    if (on)
      c.Fill(pad - S(10), y, c.w - pad + S(10), y + row_h - S(2), 0x24507A, 235);
    const uint32_t colour = !r.enabled ? 0x7A8494 : on ? 0xFFFFFF : 0xC8D2E0;
    c.Text(row, pad, y + S(3), r.label, colour);
    const std::string value = on && r.enabled ? "\xE2\x80\xB9 " + r.value + " \xE2\x80\xBA" : r.value;
    c.Text(row, c.w - pad - WidthOf(row, value), y + S(3), value, colour);
  }
  y += S(14);
  for (const std::string &l : note) {
    c.Text(small, pad, y, l, 0xDCE4EE);
    y += small_h;
  }
  y = c.h - pad - small_h * int(footer.size());
  for (const std::string &l : footer) {
    c.Text(small, pad, y, l, 0x8FA6BF);
    y += small_h;
  }
  return c;
}

bool Init(VideoState &s) {
  if (g.ready || g.failed)
    return g.ready;
  g.failed = true;
  if (!s.present_vs || !s.utility_layout)
    return false;
  g.ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(popup_ps), "popup_ps");
  if (!g.ps)
    return false;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = g.ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = kBackFormat;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::AlphaBlend();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  g.pipeline = s.device->createGraphicsPipeline(desc);
  g.list = s.queue->createCommandList();
  g.fence = s.device->createCommandFence();
  g.slot = Video::AllocateTextureSlotLocked();
  g.ready = g.pipeline && g.list && g.fence && g.slot != kInvalidDescriptor;
  g.failed = !g.ready;
  if (g.failed)
    RGPU_WARN("[game menu] cannot be drawn");
  return g.ready;
}

// The panel's image, uploaded with its own list and waited for (once a key press, not a frame): with it done every
// frame submitted before is too, so the texture it replaces is not read any more (achievement_popup.cpp).
bool Update(VideoState &s, uint32_t out_h) {
  renut::nxs::MenuText text;
  const uint32_t version = renut::nxs::GameMenuContent(text);
  const Canvas c = Compose(text, out_h);
  auto texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(uint32_t(c.w), uint32_t(c.h), 1, kFormat));
  auto view = texture ? texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat)) : nullptr;
  const uint32_t row_texels = (uint32_t(c.w) + 63) & ~63u;  // 256-byte rows
  auto staging = s.device->createBuffer(plume::RenderBufferDesc::UploadBuffer(uint64_t(row_texels) * c.h * 4));
  auto *texels = staging ? static_cast<uint8_t *>(staging->map()) : nullptr;
  if (!view || !texels)
    return false;
  for (int y = 0; y < c.h; ++y)
    std::memcpy(texels + size_t(y) * row_texels * 4, c.rgba.data() + size_t(y) * c.w * 4, size_t(c.w) * 4);
  staging->unmap();
  plume::RenderCommandList *cmd = g.list.get();
  cmd->begin();
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(texture.get(), plume::RenderTextureLayout::COPY_DEST));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::PlacedFootprint(staging.get(), kFormat, uint32_t(c.w),
                                                                           uint32_t(c.h), 1, row_texels, 0),
                         0, 0, 0, nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(texture.get(), plume::RenderTextureLayout::SHADER_READ));
  cmd->end();
  const plume::RenderCommandList *lists[] = {cmd};
  s.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, g.fence.get());
  s.queue->waitForCommandFence(g.fence.get());
  Video::SetTextureSlotLocked(g.slot, texture.get(), view.get());
  g.texture = std::move(texture);
  g.view = std::move(view);
  g.width = uint32_t(c.w);
  g.height = uint32_t(c.h);
  g.version = version;
  g.out_h = out_h;
  return true;
}

}  // namespace

void ShutdownLocked(VideoState &) {
  if (g.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(g.slot);
  g = Panel();
}

bool DrawLocked(VideoState &s, plume::RenderCommandList *cmd, uint32_t out_w, uint32_t out_h) {
  const uint32_t version = renut::nxs::GameMenuVersion();
  if (!version) [[likely]]
    return false;
  if (!Init(s) || ((version != g.version || out_h != g.out_h) && !Update(s, out_h)))
    return false;
  const int32_t x = int32_t(out_h / 24), y = int32_t(out_h - std::min(g.height, out_h)) / 2;
  if (x + int32_t(g.width) > int32_t(out_w))
    return false;
  cmd->setViewports(plume::RenderViewport(float(x), float(y), float(g.width), float(g.height)));
  cmd->setScissors(plume::RenderRect(x, y, x + int32_t(g.width), y + int32_t(g.height)));
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setPipeline(g.pipeline.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  UtilityPush push{};
  push.scale[0] = push.scale[1] = 1.0f;
  push.translate[0] = -float(x);
  push.translate[1] = -float(y);
  push.texture_index = g.slot;
  push.sampler_index = kLinearClampSamplerSlot;
  push.param0 = 1.0f;
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  return true;
}

}  // namespace renut::gpu::game_menu

#else

namespace renut::gpu::game_menu {
void ShutdownLocked(VideoState &) {}
bool DrawLocked(VideoState &, plume::RenderCommandList *, uint32_t, uint32_t) { return false; }
}  // namespace renut::gpu::game_menu

#endif
