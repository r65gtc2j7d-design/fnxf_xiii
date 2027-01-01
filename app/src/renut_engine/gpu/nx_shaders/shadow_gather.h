// perf/exact-cpu (2026-12-31, fnxf_xiii_deko3d_shadow_gather): the shadow filter's nine point reads as four gathers.
//
// The game's shadow programs read the 3 x 3 texels around a place of the shadow map one by one (tfetch2DLevel at the
// offsets -1.5, -0.5 and 0.5 on each axis: the texels c - 1, c and c + 1, c = floor(uv * size - 0.5)), then compare and
// blend them themselves. A gather returns 2 x 2 texels in one read: four of them, at the corners c and c + 1 (half a
// texel from any rounding), hold the same nine. Only where the draw samples the map with a point filter, one level and no
// dynamic resolution: constant 915, given per draw (render/draw.cpp, ShadowGatherDrawLocked); 0, the default: the nine.
#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

namespace renut::nxs {

// The pass over a pixel shader's GLSL after BoundTexturePass; 'binding' the texture binding read so (-1: no such filter).
inline std::string ShadowGatherPass(const std::string &glsl, int *binding = nullptr) {
  if (binding)
    *binding = -1;
  static constexpr std::string_view kCall = " = tfetch2DLevel(dk_tex_b";
  size_t main_at = glsl.find("\nvoid fnxf_xiiiPsMain()\n{\n");  // (after MotionVectorPass)
  if (main_at == std::string::npos)
    main_at = glsl.find("\nvoid main()\n{\n");
  if (main_at == std::string::npos)
    return glsl;
  struct Read {
    std::string dest;  // "r12.x"
    int i, j;          // the texel, from c
  };
  auto cell = [](std::string_view o) { return o == "-1.5" ? -1 : o == "-0.5" ? 0 : o == "0.5" ? 1 : 9; };
  std::string out = glsl;
  bool any = false;
  for (size_t at = out.find(kCall, main_at); at != std::string::npos; at = out.find(kCall, at + 1)) {
    const size_t first = out.rfind('\n', at) + 1;
    Read reads[9];
    std::string args;  // "dk_tex_b0, DK_TEX_SIZE_0, DK_TEX_WORD_0, r6.wy, "
    uint32_t seen = 0;
    size_t line = first;
    int n = 0;
    for (; n < 9; ++n) {
      const size_t end = out.find('\n', line);
      if (end == std::string::npos)
        break;
      const std::string_view l(out.data() + line, end - line);
      const size_t c = l.find(kCall), f = l.find("float2(");
      if (l.empty() || l[0] != '\t' || c == std::string_view::npos || f == std::string_view::npos || f < c)
        break;
      const std::string_view dest = l.substr(1, c - 1), a = l.substr(c + 17, f - (c + 17)), rest = l.substr(f + 7);
      const size_t comma = rest.find(", "), close = rest.find(')');
      if (comma == std::string_view::npos || close == std::string_view::npos || comma > close ||
          rest.substr(close) != "), lod).x;" || dest.size() < 4 || dest[0] != 'r' || dest[dest.size() - 2] != '.')
        break;
      if (n == 0)
        args = std::string(a);
      const int i = cell(rest.substr(0, comma)), j = cell(rest.substr(comma + 2, close - comma - 2));
      if (a != args || i == 9 || j == 9 || (seen & (1u << ((j + 1) * 3 + i + 1))))
        break;
      seen |= 1u << ((j + 1) * 3 + i + 1);
      reads[n] = {std::string(dest), i, j};
      line = end + 1;
    }
    if (n != 9)
      continue;
    // "dk_tex_bK, DK_TEX_SIZE_K, DK_TEX_WORD_K, rN.ab, "
    const size_t p1 = args.find(", "), p2 = args.find(", ", p1 + 2), p3 = args.find(", ", p2 + 2);
    if (p3 == std::string::npos || args.size() < p3 + 4)
      continue;
    const std::string tex = args.substr(0, p1), size = args.substr(p1 + 2, p2 - p1 - 2);
    const std::string uv = args.substr(p3 + 2, args.size() - p3 - 4);
    const std::string uv_reg = uv.substr(0, uv.find('.') + 1);
    bool clear = uv.size() == uv_reg.size() + 2 && uv[0] == 'r';
    for (const Read &r : reads)
      clear = clear && r.dest.compare(0, uv_reg.size(), uv_reg) != 0;  // no read writes the coordinates of the next
    if (!clear)
      continue;
    std::string code = "\tif (g_fnxf_xiiiShadowGather != 0u) {\n\t\tconst vec2 sgSize = vec2(" + size +
                       ");\n\t\tconst vec2 sgC = floor(" + uv + " * sgSize - 0.5 + 0.001953125);\n";
    static constexpr const char *kAt[4] = {"sgC", "sgC + vec2(1.0, 0.0)", "sgC + vec2(0.0, 1.0)", "sgC + vec2(1.0, 1.0)"};
    for (int g = 0; g < 4; ++g)
      code += "\t\tconst vec4 sg" + std::to_string(g) + " = textureGather(" + tex + ", (" + kAt[g] + ") / sgSize);\n";
    for (const Read &r : reads) {
      const int gx = r.i == 1, gy = r.j == 1;            // the gather whose 2 x 2 holds it
      const int x = r.i + 1 - gx, y = r.j + 1 - gy;      // its place there: 0 or 1
      code += "\t\t" + r.dest + " = sg" + std::to_string(gy * 2 + gx) + "." + (y ? (x ? "y" : "x") : (x ? "z" : "w")) + ";\n";
    }
    code += "\t} else {\n" + out.substr(first, line - first) + "\t}\n";
    if (binding)
      *binding = std::atoi(tex.c_str() + 8);
    out.replace(first, line - first, code);
    any = true;
    at = first + code.size() - 1;
    break;  // one filter a shader: the constant is the draw's word on one texture
  }
  if (!any)
    return glsl;
  out.insert(main_at + 1, "// fnxf_xiii_deko3d_shadow_gather\n#ifndef SPIRV_CROSS_CONSTANT_ID_915\n#define SPIRV_CROSS_CONSTANT_ID_915 0u\n"
                          "#endif\nconst uint g_fnxf_xiiiShadowGather = SPIRV_CROSS_CONSTANT_ID_915;\n");
  return out;
}

}  // namespace renut::nxs
