// kfp - ReXGlue Recompiled Project
//
// Native renderer, stage N0: survey hooks. They watch the game's NGL render nodes and the
// Direct3D draw calls under them and log, every few seconds, how many nodes of each type a
// frame renders, how many draws each type issues, and how many different shaders and meshes the
// scene nodes use, plus one-time hex dumps of a few node, shader and mesh objects for working out
// their layout. Nothing is changed. Turned on by the file kfp_native_survey in the app's files
// folder (checked once at start).

#include "generated/default/kfp_funcs.h"

#include <array>
#include <cstdio>
#include <string>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/kernel/guest_memory.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/midasm.h>

namespace {

enum NodeType : int {
  kNone,
  kFXShader,
  kMorph,
  kSimpleMesh,
  kBillboard,
  kApsOther,
  kShrimp,
  kQuad,
  kString,
  kDebugLine,
  kTypeCount
};
const char* const kTypeNames[kTypeCount] = {"outside", "fx",   "morph",  "apsmesh", "billboard",
                                            "apsquad", "shrimp", "quad", "string",  "debugline"};

bool Enabled() {
  static const bool enabled = [] {
    const char* dirs[] = {"/storage/emulated/0/Android/data/io.github.zapiltar.kfprecomp/files/",
                          "./"};
    for (const char* dir : dirs) {
      if (FILE* f = std::fopen((std::string(dir) + "kfp_native_survey").c_str(), "rb")) {
        std::fclose(f);
        return true;
      }
    }
    return false;
  }();
  return enabled;
}

struct Survey {
  int current = kNone;
  u64 frames = 0;
  std::array<u64, kTypeCount> nodes{};
  std::array<u64, kTypeCount> draws{};
  std::unordered_set<u32> fx_shaders, fx_meshes, fx_contexts, fx_passes;
  int dumps = 0;
};
Survey survey;
int parent_tag = -1;
std::array<u64, 9> parent_calls{};

u32 Load32(u32 address) {
  auto* memory = rex::kernel::detail::GetProcessGuestMemory();
  if (!memory) return 0;
  auto loaded = memory->Load<u32>(address);
  return loaded ? __builtin_bswap32(*loaded) : 0xDEADDEADu;
}

void Dump(const char* what, u32 address, u32 bytes) {
  if (address < 0x40000000u) {
    REXGPU_INFO("KFPN0 dump {} {:08X} (not a heap pointer)", what, address);
    return;
  }
  std::string line;
  for (u32 i = 0; i < bytes; i += 4) {
    char word[12];
    std::snprintf(word, sizeof(word), "%08X ", Load32(address + i));
    line += word;
  }
  REXGPU_INFO("KFPN0 dump {} {:08X}: {}", what, address, line);
}

void Enter(int type, u32 node) {
  if (!Enabled()) return;
  if (type == kSimpleMesh) parent_tag = 7;
  survey.current = type;
  ++survey.nodes[type];
  if (type == kFXShader) {
    const u32 mesh = Load32(node + 16), shader = Load32(node + 20), context = Load32(node + 24),
              pass = Load32(node + 28);
    survey.fx_meshes.insert(mesh);
    survey.fx_contexts.insert(context);
    survey.fx_passes.insert(pass);
    if (survey.fx_shaders.insert(shader).second && survey.dumps < 6 && survey.frames > 300) {
      ++survey.dumps;
      Dump("fxnode", node, 64);
      Dump("fxshader", shader, 160);
      Dump("fxmesh", mesh, 160);
      Dump("fxcontext", context, 96);
      Dump("fxpass", pass, 64);
    }
  }
}

void Leave() { survey.current = kNone; }

}  // namespace

// Node render functions (vtable slot 2 of each node class); r3 is the node.
REX_MIDASM_HOOK(KfpN0FX, (PPCRegister& node)) {
  if (Enabled()) { parent_tag = 0; ++parent_calls[0]; }
  Enter(kFXShader, node.u32);
}
REX_MIDASM_AT(KfpN0FX, 0x826F54E8, before, r3);
REX_MIDASM_HOOK(KfpN0Morph, (PPCRegister& node)) { Enter(kMorph, node.u32); }
REX_MIDASM_AT(KfpN0Morph, 0x828380E0, before, r3);
REX_MIDASM_HOOK(KfpN0SimpleMesh, (PPCRegister& node)) { Enter(kSimpleMesh, node.u32); }
REX_MIDASM_AT(KfpN0SimpleMesh, 0x8288B2B8, before, r3);
REX_MIDASM_HOOK(KfpN0Billboard, (PPCRegister& node)) { Enter(kBillboard, node.u32); }
REX_MIDASM_AT(KfpN0Billboard, 0x826FFD20, before, r3);
REX_MIDASM_HOOK(KfpN0ApsUVA, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsUVA, 0x828CDB78, before, r3);
REX_MIDASM_HOOK(KfpN0ApsColorBillboard, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsColorBillboard, 0x828CDB00, before, r3);
REX_MIDASM_HOOK(KfpN0ApsColorUVA, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsColorUVA, 0x828CDA88, before, r3);
REX_MIDASM_HOOK(KfpN0ApsRect, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsRect, 0x828CDA10, before, r3);
REX_MIDASM_HOOK(KfpN0ApsUVARect, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsUVARect, 0x828CD998, before, r3);
REX_MIDASM_HOOK(KfpN0ApsColorUVARect, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsColorUVARect, 0x828CD920, before, r3);
REX_MIDASM_HOOK(KfpN0ApsColorRect, (PPCRegister& node)) { Enter(kApsOther, node.u32); }
REX_MIDASM_AT(KfpN0ApsColorRect, 0x828CD8A8, before, r3);
REX_MIDASM_HOOK(KfpN0Shrimp, (PPCRegister& node)) { Enter(kShrimp, node.u32); }
REX_MIDASM_AT(KfpN0Shrimp, 0x826FF620, before, r3);
REX_MIDASM_HOOK(KfpN0Quad, (PPCRegister& node)) { Enter(kQuad, node.u32); }
REX_MIDASM_AT(KfpN0Quad, 0x828CD620, before, r3);
REX_MIDASM_HOOK(KfpN0String, (PPCRegister& node)) { Enter(kString, node.u32); }
REX_MIDASM_AT(KfpN0String, 0x828CCF78, before, r3);
REX_MIDASM_HOOK(KfpN0DebugLine, (PPCRegister& node)) { Enter(kDebugLine, node.u32); }
REX_MIDASM_AT(KfpN0DebugLine, 0x828CD768, before, r3);

// Exits of the long render functions (their final branch to the register-restore helper).
REX_MIDASM_HOOK(KfpN0Leave, ()) { Leave(); }
REX_MIDASM_AT(KfpN0Leave, 0x826F5A38, before);
REX_MIDASM_HOOK(KfpN0LeaveMorph, ()) { Leave(); }
REX_MIDASM_AT(KfpN0LeaveMorph, 0x82838394, before);
REX_MIDASM_HOOK(KfpN0LeaveSimpleMesh, ()) { Leave(); }
REX_MIDASM_AT(KfpN0LeaveSimpleMesh, 0x8288B6C0, before);
REX_MIDASM_HOOK(KfpN0LeaveString, ()) { Leave(); }
REX_MIDASM_AT(KfpN0LeaveString, 0x828CD3F4, before);

// Who issues the draws: the game functions that call the Direct3D draw functions ("wrappers"),
// and the callers of the shared mesh-draw helper 0x82867E30 ("parents"). Each hook tags the
// function at entry; draws count against the latest tags.
constexpr u32 kWrappers[] = {0x82867E30, 0x82702F18, 0x8219FCC8, 0x8219FF20, 0x827F7730,
                             0x825F4A50, 0x821A1760, 0x821F05D8, 0x82200C20, 0x826F4B68,
                             0x826F4BC8};
constexpr u32 kParents[] = {0x826F54E8, 0x826F5A40, 0x8281CE68, 0x82857890,
                            0x828827E0, 0x82884980, 0x82885C98, 0x8288B2B8};
constexpr int kWrapperCount = sizeof(kWrappers) / 4, kParentCount = sizeof(kParents) / 4;
int wrapper_tag = -1;
std::array<u64, kWrapperCount + 1> wrapper_draws{};
std::array<u64, kParentCount + 1> parent_draws{};
static_assert(kParentCount + 1 == 9);

void Wrapper(int i) {
  if (Enabled()) wrapper_tag = i;
}
void Parent(int i, u32 node) {
  if (!Enabled()) return;
  parent_tag = i;
  ++parent_calls[i];
  if (i == 1) Enter(kFXShader, node);
}
void CaptureDominant(u32 device);
std::unordered_map<u32, u64> draw_returns;
std::unordered_map<u64, u64> shader_pairs;
std::unordered_map<u32, u64> material_records;
std::unordered_set<u32> dumped_records;
int material_dumps = 0;
void CountDraw(u32 lr) {
  if (!Enabled()) return;
  ++draw_returns[lr];
  ++survey.draws[survey.current];
  ++wrapper_draws[wrapper_tag < 0 ? kWrapperCount : wrapper_tag];
  if (wrapper_tag == 0) ++parent_draws[parent_tag < 0 ? kParentCount : parent_tag];
}

u32 current_mesh = 0;
REX_MIDASM_HOOK(KfpN0W0, (PPCRegister& mesh)) {
  Wrapper(0);
  current_mesh = mesh.u32;
}
REX_MIDASM_AT(KfpN0W0, 0x82867E30, before, r3);
REX_MIDASM_HOOK(KfpN0W1, ()) { Wrapper(1); }
REX_MIDASM_AT(KfpN0W1, 0x82702F18, before);
REX_MIDASM_HOOK(KfpN0W2, ()) { Wrapper(2); }
REX_MIDASM_AT(KfpN0W2, 0x8219FCC8, before);
REX_MIDASM_HOOK(KfpN0W3, ()) { Wrapper(3); }
REX_MIDASM_AT(KfpN0W3, 0x8219FF20, before);
REX_MIDASM_HOOK(KfpN0W4, ()) { Wrapper(4); }
REX_MIDASM_AT(KfpN0W4, 0x827F7730, before);
REX_MIDASM_HOOK(KfpN0W5, ()) { Wrapper(5); }
REX_MIDASM_AT(KfpN0W5, 0x825F4A50, before);
REX_MIDASM_HOOK(KfpN0W6, ()) { Wrapper(6); }
REX_MIDASM_AT(KfpN0W6, 0x821A1760, before);
REX_MIDASM_HOOK(KfpN0W7, ()) { Wrapper(7); }
REX_MIDASM_AT(KfpN0W7, 0x821F05D8, before);
REX_MIDASM_HOOK(KfpN0W8, ()) { Wrapper(8); }
REX_MIDASM_AT(KfpN0W8, 0x82200C20, before);
REX_MIDASM_HOOK(KfpN0W9, ()) { Wrapper(9); }
REX_MIDASM_AT(KfpN0W9, 0x826F4B68, before);
REX_MIDASM_HOOK(KfpN0W10, ()) { Wrapper(10); }
REX_MIDASM_AT(KfpN0W10, 0x826F4BC8, before);
REX_MIDASM_HOOK(KfpN0P1, (PPCRegister& node)) { Parent(1, node.u32); }
REX_MIDASM_AT(KfpN0P1, 0x826F5A40, before, r3);
REX_MIDASM_HOOK(KfpN0P2, (PPCRegister& node)) { Parent(2, node.u32); }
REX_MIDASM_AT(KfpN0P2, 0x8281CE68, before, r3);
REX_MIDASM_HOOK(KfpN0P3, (PPCRegister& node)) { Parent(3, node.u32); }
REX_MIDASM_AT(KfpN0P3, 0x82857890, before, r3);
REX_MIDASM_HOOK(KfpN0P4, (PPCRegister& node)) { Parent(4, node.u32); }
REX_MIDASM_AT(KfpN0P4, 0x828827E0, before, r3);
REX_MIDASM_HOOK(KfpN0P5, (PPCRegister& node)) { Parent(5, node.u32); }
REX_MIDASM_AT(KfpN0P5, 0x82884980, before, r3);
REX_MIDASM_HOOK(KfpN0P6, (PPCRegister& node)) { Parent(6, node.u32); }
REX_MIDASM_AT(KfpN0P6, 0x82885C98, before, r3);

// The five Direct3D draw functions.
REX_MIDASM_HOOK(KfpN0Draw, (PPCContext& ctx)) {
  CountDraw(u32(ctx.lr));
  if (Enabled()) {
    const u32 device = u32(ctx.r3.u64);
    const u64 pair = (u64(Load32(device + 12692)) << 32) | Load32(device + 12696);
    ++shader_pairs[pair];
    if (pair == 0x400C5DA0400C55B0ull) CaptureDominant(device);
  }
}
REX_MIDASM_AT(KfpN0Draw, 0x82201620, before, ctx);

// N1 capture: for the most-drawn shader pair, write the shader objects, the memory their
// pointers lead to, the mesh block and the device's fetch constants to kfp_n1_capture.bin.
u32 last_record = 0;
void CaptureDominant(u32 device) {
  static int captured = 0;
  if (captured >= 3 || survey.frames < 600) return;
  ++captured;
  static FILE* out = nullptr;
  if (!out) {
    out = std::fopen(
        "/storage/emulated/0/Android/data/io.github.zapiltar.kfprecomp/files/kfp_n1_capture.bin",
        "wb");
    if (!out) return;
  }
  auto block = [&](const char* tag, u32 address, u32 bytes) {
    char header[32] = {};
    std::snprintf(header, sizeof(header), "%s", tag);
    std::fwrite(header, 1, 32, out);
    const u32 be[2] = {__builtin_bswap32(address), __builtin_bswap32(bytes)};
    std::fwrite(be, 4, 2, out);
    for (u32 i = 0; i < bytes; i += 4) {
      const u32 v = __builtin_bswap32(Load32(address + i));
      std::fwrite(&v, 4, 1, out);
    }
  };
  const u32 vs = Load32(device + 12692), ps = Load32(device + 12696);
  block("device", device, 16384);
  for (u32 object : {vs, ps}) {
    block(object == vs ? "vs" : "ps", object, 256);
    for (u32 i = 0; i < 256; i += 4) {
      const u32 v = Load32(object + i);
      if (v >= 0x40000000u && (v & 3) == 0 && v != 0xDEADDEADu &&
          (v >> 24) != 0x3F && (v >> 24) != 0xBF && (v >> 24) != 0x42 && (v >> 24) != 0x41) {
        char tag[32];
        std::snprintf(tag, sizeof(tag), "%s+%u", object == vs ? "vs" : "ps", i);
        block(tag, v, 16384);
      }
    }
  }
  if (current_mesh) block("mesh", current_mesh, 256);
  if (last_record) block("record", last_record, 228);
  std::fflush(out);
  REXGPU_INFO("KFPN1 captured dominant pair {:08X}/{:08X} mesh {:08X} record {:08X}", vs, ps,
              current_mesh, last_record);
}

// Material setup shared by both mesh paths: r4 is the 228-byte pass record.
REX_MIDASM_HOOK(KfpN0Material, (PPCRegister& record)) {
  if (!Enabled()) return;
  const u32 r = record.u32;
  last_record = r;
  ++material_records[r];
  if (survey.frames > 600 && material_dumps < 8 && dumped_records.insert(r).second &&
      (dumped_records.size() % 7) == 1) {
    ++material_dumps;
    Dump("record", r, 228);
    for (u32 i = 0; i < 228; i += 4) {
      const u32 v = Load32(r + i);
      if (v >= 0x40000000u && v < 0x80000000u) {
        char what[32];
        std::snprintf(what, sizeof(what), "record+%u", i);
        Dump(what, v, 96);
      }
    }
  }
}
REX_MIDASM_AT(KfpN0Material, 0x827ECE60, before, r4);
REX_MIDASM_HOOK(KfpN0Draw2, (PPCContext& ctx)) { CountDraw(u32(ctx.lr)); }
REX_MIDASM_AT(KfpN0Draw2, 0x82201238, before, ctx);
REX_MIDASM_HOOK(KfpN0Draw3, (PPCContext& ctx)) { CountDraw(u32(ctx.lr)); }
REX_MIDASM_AT(KfpN0Draw3, 0x82200780, before, ctx);
REX_MIDASM_HOOK(KfpN0Draw4, (PPCContext& ctx)) { CountDraw(u32(ctx.lr)); }
REX_MIDASM_AT(KfpN0Draw4, 0x82201A78, before, ctx);
REX_MIDASM_HOOK(KfpN0Draw5, (PPCContext& ctx)) { CountDraw(u32(ctx.lr)); }
REX_MIDASM_AT(KfpN0Draw5, 0x82201EF0, before, ctx);

// Frame boundary: called from the present hook (KfpFramePace in kfp_hooks.cpp).
namespace kfp {
void NativeSurveyFrame() {
  if (!Enabled()) return;
  survey.current = kNone;
  wrapper_tag = -1;
  parent_tag = -1;
  if (++survey.frames % 150) return;
  std::string line;
  for (int t = 0; t < kTypeCount; ++t) {
    if (!survey.nodes[t] && !survey.draws[t]) continue;
    char part[96];
    std::snprintf(part, sizeof(part), " %s %.1f/%.1f", kTypeNames[t], survey.nodes[t] / 150.0,
                  survey.draws[t] / 150.0);
    line += part;
  }
  REXGPU_INFO("KFPN0 frame {} nodes/draws per frame:{} | fx shaders {} meshes {} contexts {} "
              "passes {}",
              survey.frames, line, survey.fx_shaders.size(), survey.fx_meshes.size(),
              survey.fx_contexts.size(), survey.fx_passes.size());
  std::string w, pr;
  for (int i = 0; i <= kWrapperCount; ++i) {
    if (!wrapper_draws[i]) continue;
    char part[48];
    std::snprintf(part, sizeof(part), " %08X:%.1f", i < kWrapperCount ? kWrappers[i] : 0u,
                  wrapper_draws[i] / 150.0);
    w += part;
  }
  for (int i = 0; i <= kParentCount; ++i) {
    if (!parent_draws[i] && !parent_calls[i]) continue;
    char part[64];
    std::snprintf(part, sizeof(part), " %08X:%.1f/%.1f", i < kParentCount ? kParents[i] : 0u,
                  parent_calls[i] / 150.0, parent_draws[i] / 150.0);
    pr += part;
  }
  std::vector<std::pair<u64, u32>> top;
  for (auto& [lr, n] : draw_returns) top.emplace_back(n, lr);
  std::sort(top.rbegin(), top.rend());
  std::string rl;
  for (size_t i = 0; i < top.size() && i < 16; ++i) {
    char part[40];
    std::snprintf(part, sizeof(part), " %08X:%.1f", top[i].second, top[i].first / 150.0);
    rl += part;
  }
  REXGPU_INFO("KFPN0 draw return addresses:{}", rl);
  {
    std::vector<std::pair<u64, u64>> sp;
    for (auto& [pair, n] : shader_pairs) sp.emplace_back(n, pair);
    std::sort(sp.rbegin(), sp.rend());
    std::string line;
    u64 covered = 0, total = 0;
    for (auto& e : sp) total += e.first;
    for (size_t i = 0; i < sp.size() && i < 24; ++i) {
      covered += sp[i].first;
      char part[48];
      std::snprintf(part, sizeof(part), " %08X/%08X:%.1f", u32(sp[i].second >> 32),
                    u32(sp[i].second), sp[i].first / 150.0);
      line += part;
    }
    REXGPU_INFO("KFPN0 shader pairs {} (top 24 cover {:.0f}%) records {}:{}", sp.size(),
                total ? 100.0 * covered / total : 0.0, material_records.size(), line);
    shader_pairs.clear();
    material_records.clear();
  }
  draw_returns.clear();
  REXGPU_INFO("KFPN0 draws by wrapper:{} | helper parents calls/draws:{}", w, pr);
  wrapper_draws.fill(0);
  parent_draws.fill(0);
  parent_calls.fill(0);
  survey.nodes.fill(0);
  survey.draws.fill(0);
  survey.fx_shaders.clear();
  survey.fx_meshes.clear();
  survey.fx_contexts.clear();
  survey.fx_passes.clear();
}
}  // namespace kfp
