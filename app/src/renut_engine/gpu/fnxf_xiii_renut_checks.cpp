// fnxf_xiii (package 27c): QueueKickFlush. See fnxf_xiii_renut_checks.h.
#include "renut_engine/gpu/fnxf_xiii_renut_checks.h"

#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/backend/video.h"

namespace fnxf_xiii::renut_gpu::checks {

void QueueKickFlush() {
  ::renut::gpu::render_thread::Queue([] {
    namespace rtw = ::renut::gpu::rtw;
    // fnxf_xiii (2026-11-05, seen14): the kick item's fills timed for [rtwork] (seen13: in "everything else")
    ::renut::gpu::CheckEarlyReadsLocked();  // perf/exact-cpu (2026-12-29, fnxf_xiii_deko3d_soft_kicks = 2)
    rtw::Timed(rtw::kKickVertexFills, [] { ::renut::gpu::FlushVertexFillsLocked(); });
    rtw::Timed(rtw::kKickTextureFills, [] { ::renut::gpu::FlushTextureFillsLocked(); });
    ::renut::gpu::Video::KickLocked();  // fnxf_xiii (2026-10-19): the ring cleaner and the kick submits
  });
}

}  // namespace fnxf_xiii::renut_gpu::checks
