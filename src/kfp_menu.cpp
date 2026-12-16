// kfp - the options menu (see kfp_menu.h).
//
// The menu reads the pad through the input system's pad filter, so it works with any controller
// SDL knows, and the game never sees the Start + Select combination. While it is open it is an
// exclusive overlay: the SDK hides the pad from the game, and buttons still held when it closes
// do not reach the game either. ImGui only draws it; navigation is our own (D-pad / left stick,
// A to choose, B to go back), since the SDK's ImGui host has no gamepad navigation.

#include "kfp_menu.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstdlib>
#include <atomic>

#include <rex/kfp_tuning.h>
#include <cstdio>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/gpu/graphics_system.h>
#include <rex/logging/log_category.h>
#include <rex/hid/input_system.h>
#include <rex/hid/pad.h>
#include <rex/kernel/xboxkrnl.h>
#include <rex/path_settings.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/ui/ui_system.h>

namespace kfp {

namespace {

using namespace rex::hid;

constexpr std::string_view kOverlayName = "kfp_menu";
constexpr std::string_view kFpsOverlayName = "kfp_fps";
constexpr u16 kCombo = kPadStart | kPadBack;

/** The buttons the game reads, in the order the bindings page lists them. */
struct ButtonInfo {
  u16 bit;
  const char* name;
  const char* key;  // name in kfp.button_map
};
constexpr std::array<ButtonInfo, 14> kButtons = {{
    {kPadA, "A", "a"},
    {kPadB, "B", "b"},
    {kPadX, "X", "x"},
    {kPadY, "Y", "y"},
    {kPadLeftShoulder, "Left bumper", "lb"},
    {kPadRightShoulder, "Right bumper", "rb"},
    {kPadLeftThumb, "Left stick press", "ls"},
    {kPadRightThumb, "Right stick press", "rs"},
    {kPadDPadUp, "D-pad up", "up"},
    {kPadDPadDown, "D-pad down", "down"},
    {kPadDPadLeft, "D-pad left", "left"},
    {kPadDPadRight, "D-pad right", "right"},
    {kPadStart, "Start", "start"},
    {kPadBack, "Back (Select)", "back"},
}};

int IndexOfBit(u16 bit) {
  for (size_t i = 0; i < kButtons.size(); ++i) {
    if (kButtons[i].bit == bit) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int IndexOfKey(std::string_view key) {
  for (size_t i = 0; i < kButtons.size(); ++i) {
    if (key == kButtons[i].key) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

class MenuSettings final : public rex::SettingOwner {
 public:
  MenuSettings() : SettingOwner("kfp") {}
  REX_SETTING(bool, boot_to_game, false,
              "Opening the app starts the game at once when it is built (the app reads this)");
  REX_SETTING(bool, show_fps, false, "Show the game's frame rate in a corner of the screen");
  REX_SETTING(bool, skip_logos, false,
              "Skip the logo movies and the copyright screen when the game starts");
  REX_SETTING(i32, render_scale, 100,
              "The game's own render size in percent of 1280x720; the picture is upscaled to the "
              "screen", rex::Range{50, 100}, rex::kRequiresRestart);
  REX_SETTING(i32, shadow_map_size, 1024,
              "Shadow map width and height in pixels (the game's is 1024)", rex::Range{256, 4096});
  REX_SETTING(bool, smooth_frames, true,
              "Hold the game itself to the frame limit, so every frame is shown evenly");
  REX_SETTING(i32, shadow_distance, 100,
              "Shadow distance in percent of the game's (60 units unless a level sets its own)",
              rex::Range{25, 200});
  REX_SETTING(i32, grass_density, 100,
              "Grass drawn, in percent of the game's; less grass is faster", rex::Range{25, 100});
  REX_SETTING(i32, reflection_size, 384,
              "Water reflection width and height in pixels (the game's is 384)", rex::Range{128, 1024});
  REX_SETTING(std::string, button_map, "",
              "Controller buttons remapped, as physical=game pairs separated by commas, "
              "such as a=b,b=a. Button names: a b x y lb rb ls rs up down left right start back");
};

MenuSettings& Settings() {
  static MenuSettings settings;
  return settings;
}

/** Physical button -> game button(s). Identity unless kfp.button_map says otherwise. */
struct ButtonMap {
  std::array<u16, 16> to_game{};

  ButtonMap() { Reset(); }

  void Reset() {
    for (int bit = 0; bit < 16; ++bit) {
      to_game[bit] = static_cast<u16>(1u << bit);
    }
  }

  static int BitIndex(u16 bit) {
    for (int i = 0; i < 16; ++i) {
      if (bit == (1u << i)) {
        return i;
      }
    }
    return -1;
  }

  void Parse(std::string_view text) {
    Reset();
    while (!text.empty()) {
      size_t comma = text.find(',');
      std::string_view pair = text.substr(0, comma);
      text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
      size_t eq = pair.find('=');
      if (eq == std::string_view::npos) {
        continue;
      }
      int from = IndexOfKey(pair.substr(0, eq));
      int to = IndexOfKey(pair.substr(eq + 1));
      if (from >= 0 && to >= 0) {
        to_game[BitIndex(kButtons[from].bit)] = kButtons[to].bit;
      }
    }
  }

  std::string Format() const {
    std::string out;
    for (const ButtonInfo& b : kButtons) {
      u16 target = to_game[BitIndex(b.bit)];
      if (target != b.bit) {
        int to = IndexOfBit(target);
        if (to >= 0) {
          out += std::format("{}{}={}", out.empty() ? "" : ",", b.key, kButtons[to].key);
        }
      }
    }
    return out;
  }

  u16 Apply(u16 physical) const {
    u16 out = static_cast<u16>(physical & kPadGuide);
    for (int bit = 0; bit < 16; ++bit) {
      if (physical & (1u << bit) && (1u << bit) != kPadGuide) {
        out |= to_game[bit];
      }
    }
    return out;
  }

  /** The physical button that gives the game button now (first match). */
  u16 PhysicalFor(u16 game) const {
    for (const ButtonInfo& b : kButtons) {
      if (to_game[BitIndex(b.bit)] == game) {
        return b.bit;
      }
    }
    return 0;
  }

  /** Makes physical give game, and swaps so the button that gave it takes physical's old job. */
  void Bind(u16 game, u16 physical) {
    u16 previous = PhysicalFor(game);
    u16 old_job = to_game[BitIndex(physical)];
    to_game[BitIndex(physical)] = game;
    if (previous && previous != physical) {
      to_game[BitIndex(previous)] = old_job;
    }
  }
};

/** State shared by the pad filter (reading thread) and the menu (UI thread). */
struct Shared {
  std::mutex mutex;
  ButtonMap map;               // guarded by mutex
  std::atomic<bool> open{false};
  std::atomic<bool> close_request{false};
  std::atomic<bool> open_request{false};
  std::atomic<long long> last_draw_ms{0};  // when the menu last drew (it may close by its F10 key)  // set by the pad filter, served by the opener thread
  std::atomic<u16> nav{0};     // physical presses for the menu while it is open
  /** Per input device (a user can have several): only the filter uses these, under the input lock. */
  struct Device {
    u64 id = 0;
    bool used = false;
    bool combo_latched = false;
    u16 last_physical = 0;
    i16 last_stick_x = 0;
    i16 last_stick_y = 0;
  };
  std::array<Device, 8> devices{};

  Device& DeviceFor(u64 id) {
    for (Device& d : devices) {
      if (d.used && d.id == id) return d;
    }
    for (Device& d : devices) {
      if (!d.used) {
        d = Device{};
        d.used = true;
        d.id = id;
        return d;
      }
    }
    return devices[0];
  }
};

Shared& State() {
  static Shared shared;
  return shared;
}

/**
 * Opens the menu, or asks an open one to close (a dialog closes by returning false from Draw).
 * Called by the pad filter with the input lock held, so it only sets flags: posting to the UI
 * thread from here wakes SDL's event loop, which may itself be waiting for the input lock.
 */
long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/** Open and drawing: closing with the F10 key hides the menu without telling it. */
bool MenuShowing() {
  return State().open.load() && NowMs() - State().last_draw_ms.load() < 500;
}

void RequestToggle() {
  if (MenuShowing()) {
    State().close_request.store(true);
    return;
  }
  State().open_request.store(true);
  State().open_request.notify_one();
}

/** Serves open requests outside every input lock. Lives as long as the process. */
void OpenerThread() {
  Shared& s = State();
  for (;;) {
    s.open_request.wait(false);
    s.open_request.store(false);
    if (rex::ui::IUISystem* ui = REX_UI()) {
      ui->PostTask([] {
        if (rex::ui::IUISystem* ui2 = REX_UI()) {
          ui2->ShowOverlay(kOverlayName, true);
        }
      });
    }
  }
}

/** The pad filter: the combination, menu input, and remapping for the game. */
void Filter(u32 user, u64 device, PadState& pad, u16& presses) {
  Shared& s = State();
  Shared::Device& d = s.DeviceFor(device);
  const u16 physical = pad.buttons;

  // Start + Select: open or close the menu, and keep both buttons from the game until released.
  if ((physical & kCombo) == kCombo) {
    if (!d.combo_latched) {
      d.combo_latched = true;
      if (user == 0) {
        RequestToggle();
      }
    }
  } else if ((physical & kCombo) == 0) {
    d.combo_latched = false;
  }

  if (MenuShowing() && user == 0) {
    // Menu navigation from new presses, the left stick acting as a D-pad.
    u16 pressed = static_cast<u16>(physical & ~d.last_physical);
    constexpr i16 kStick = 20000;
    auto edge = [](i16 now, i16 before, bool positive) {
      return positive ? (now > kStick && before <= kStick) : (now < -kStick && before >= -kStick);
    };
    if (edge(pad.thumb_ly, d.last_stick_y, true)) pressed |= kPadDPadUp;
    if (edge(pad.thumb_ly, d.last_stick_y, false)) pressed |= kPadDPadDown;
    if (edge(pad.thumb_lx, d.last_stick_x, true)) pressed |= kPadDPadRight;
    if (edge(pad.thumb_lx, d.last_stick_x, false)) pressed |= kPadDPadLeft;
    if (d.combo_latched) {
      pressed = static_cast<u16>(pressed & ~kCombo);
    }
    s.nav.fetch_or(pressed);
  }
  d.last_physical = physical;
  d.last_stick_x = pad.thumb_lx;
  d.last_stick_y = pad.thumb_ly;

  u16 hidden = d.combo_latched ? kCombo : 0;
  // While Select is held, Start waits for the combination instead of pausing the game.
  if (physical & kPadBack) {
    hidden |= kPadStart;
  }
  {
    std::lock_guard lock(s.mutex);
    pad.buttons = s.map.Apply(static_cast<u16>(physical & ~hidden));
    presses = s.map.Apply(static_cast<u16>(presses & ~hidden));
  }
}

void SetSetting(std::string_view name, const std::string& text) {
  if (auto r = REX_SETTINGS().SetText(name, text); !r) {
    std::fprintf(stderr, "kfp menu: %.*s = %s failed\n", static_cast<int>(name.size()), name.data(),
                 text.c_str());
  }
}

std::string SettingText(std::string_view name) {
  auto found = REX_SETTINGS().Find(name);
  return found ? (*found)->GetText() : std::string{};
}

// --- look: the same colours and layout as the app's own screen (SetupActivity) ------------------

constexpr ImU32 Rgb(int r, int g, int b, int a = 255) {
  return IM_COL32(r, g, b, a);
}
constexpr ImU32 kPanel = Rgb(28, 23, 18);
constexpr ImU32 kCard = Rgb(38, 32, 26);
constexpr ImU32 kCardFocus = Rgb(58, 48, 36);
constexpr ImU32 kTabBar = Rgb(20, 16, 12);
constexpr ImU32 kAccent = Rgb(236, 190, 92);
constexpr ImU32 kAccentDark = Rgb(64, 46, 18);
constexpr ImU32 kOnAccent = Rgb(30, 20, 8);
constexpr ImU32 kText = Rgb(240, 234, 222);
constexpr ImU32 kTextDim = Rgb(166, 156, 140);
constexpr ImU32 kTextFaint = Rgb(110, 102, 92);

/** The system's Roboto (the app's font) when there is one, else ImGui's own. */
ImFont* g_font = nullptr;

void LoadFont() {
  if (g_font) {
    return;
  }
  rex::ui::IUISystem* ui = REX_UI();
  if (!ui) {
    return;
  }
  for (const char* path : {"/system/fonts/RobotoStatic-Regular.ttf", "/system/fonts/Roboto-Regular.ttf",
                           "C:\\Windows\\Fonts\\segoeui.ttf"}) {
    if (std::FILE* f = std::fopen(path, "rb")) {
      std::fclose(f);
      ImFontConfig config;
      config.OversampleH = config.OversampleV = 2;
      g_font = ui->GetImGuiIO().Fonts->AddFontFromFileTTF(path, 32.0f, &config);
      return;
    }
  }
}

/** The overlay. */
class MenuDialog final : public rex::ui::DialogBase {
 public:
  bool WantsExclusiveInput() const override { return true; }
  bool NeedsContinuousPaint() const override { return true; }

  void OnShow() override {
    LoadFont();
    State().nav.store(0);
    State().close_request.store(false);
    State().last_draw_ms.store(NowMs());
    State().open.store(true);
    tab_ = kTabGraphics;
    row_ = 0;
    scroll_ = 0.0f;
    capturing_ = -1;
    quit_armed_ = false;
    changed_ = false;
    restart_needed_ = false;
  }

  void OnClose() override { Close(); }

  bool Draw(ImGuiIO& io) override {
    // Navigation comes from the pad filter, which runs whenever the game reads its pad (every
    // frame, also while the menu hides the pad from it). Draw must not read the pad itself: the
    // input system can hold its lock while it waits for this (the UI) thread, which deadlocks.
    State().last_draw_ms.store(NowMs());
    const u16 nav = State().nav.exchange(0);
    BuildRows();
    if (State().close_request.exchange(false) || !HandleInput(nav)) {
      return false;  // the SDK calls OnClose and removes the dialog
    }
    BuildRows();

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::Begin("##kfp_menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    Paint(io, ImGui::GetWindowDrawList());
    ImGui::End();
    return true;
  }

 private:
  enum Tab { kTabGame, kTabControls, kTabGraphics, kTabCount };
  static constexpr const char* kTabNames[kTabCount] = {"Game", "Controls", "Graphics"};

  /** A setting with a fixed list of choices: the same ones as the app. */
  struct Choice {
    const char* label;
    const char* help;
    const char* setting;
    const char* setting2;  // set to the same value, or null
    std::array<const char*, 4> values;
    std::array<const char*, 4> names;
    int count;
    bool restart;
  };
  static constexpr std::array<Choice, 16> kChoices = {{
      {"Aspect ratio", "The game is 16:9, like the Thor's screen.", "gpu.xenos.present_letterbox",
       nullptr, {"true", "false"}, {"Original", "Stretch to screen"}, 2, false},
      {"Frame rate limit", nullptr, "gpu.frame_limit", nullptr, {"30", "60", "120", "0"},
       {"30 fps", "60 fps", "120 fps", "Off"}, 4, false},
      {"VSync", "Stops tearing. Off can lower input delay.", "gpu.vsync", nullptr,
       {"true", "false"}, {"On", "Off"}, 2, false},
      {"Internal resolution", "Higher is sharper and needs more GPU power.",
       "gpu.resolution_scale_x", "gpu.resolution_scale_y", {"1", "2", "3"},
       {"720p (native)", "1440p (2x)", "2160p (3x)"}, 3, true},
      {"Anti-aliasing", "Smooths jagged edges.", "gpu.xenos.swap_post_effect", nullptr,
       {"none", "fxaa", "fxaa_extreme"}, {"Off", "FXAA", "FXAA (strong)"}, 3, true},
      {"Open the game directly", "Skip the app's screen once the game is built.",
       "kfp.boot_to_game", nullptr, {"false", "true"}, {"Off", "On"}, 2, false},
      {"Frame rate counter", "The game's frames per second, in the top-left corner.",
       "kfp.show_fps", nullptr, {"false", "true"}, {"Off", "On"}, 2, false},
      {"Skip boot logos", "Applies the next time the game starts.", "kfp.skip_logos", nullptr,
       {"false", "true"}, {"Off", "On"}, 2, false},
      {"Fast shader math", "About 2 ms faster per frame. Off is exact to the Xbox 360.",
       "gpu.xenos.fast_shader_math", nullptr, {"false", "true"}, {"Off", "On"}, 2, true},
      {"Shadow quality", "Sharper shadows need more GPU power.", "kfp.shadow_map_size", nullptr,
       {"512", "1024", "2048"}, {"512", "1024 (original)", "2048"}, 3, true},
      {"Queued frames", "Fewer lowers input delay; 1 may cost some frame rate.",
       "gpu.vulkan.frames_queued", nullptr, {"1", "2", "3"}, {"1", "2", "3 (original)"}, 3, false},
      {"Smooth frame pacing", "Shows every frame evenly at the frame rate limit.",
       "kfp.smooth_frames", nullptr, {"true", "false"}, {"On", "Off"}, 2, false},
      {"Shadow distance", "How far away objects still cast shadows.", "kfp.shadow_distance",
       nullptr, {"50", "75", "100", "150"}, {"50%", "75%", "100% (original)", "150%"}, 4, true},
      {"Water reflections", "The reflections in water.", "kfp.reflection_size", nullptr,
       {"192", "256", "384"}, {"192", "256", "384 (original)"}, 3, true},
      {"Render resolution", "The game draws at this size and is upscaled to the screen.",
       "kfp.render_scale", nullptr, {"50", "75", "100"},
       {"640x360 (0.5x)", "960x540 (0.75x)", "1280x720 (original)"}, 3, true},
      {"Grass density", "Less grass is faster, about 2 ms at 50%, 3 ms at 25%.", "kfp.grass_density", nullptr,
       {"25", "50", "75", "100"}, {"25%", "50%", "75%", "100% (original)"}, 4, false},
  }};

  enum class Kind { kSection, kNote, kChoice, kAction, kBinding };
  enum Action { kResume, kReset, kQuit };
  struct Row {
    Kind kind;
    const char* text;
    int index;  // choice index, action, or button index
  };

  /** The rows of the current tab. */
  void BuildRows() {
    rows_.clear();
    switch (tab_) {
      case kTabGame:
        rows_.push_back({Kind::kSection, "Game", 0});
        rows_.push_back({Kind::kAction, "Resume", kResume});
        rows_.push_back({Kind::kChoice, nullptr, 6});
        rows_.push_back({Kind::kAction,
                         quit_armed_ ? "Quit game: press A again to quit" : "Quit game", kQuit});
        rows_.push_back({Kind::kChoice, nullptr, 5});
        rows_.push_back({Kind::kChoice, nullptr, 7});
        break;
      case kTabControls:
        rows_.push_back({Kind::kSection, "Button bindings", 0});
        rows_.push_back({Kind::kNote,
                         capturing_ >= 0 ? "Press the controller button you want. Select cancels."
                                         : "Choose a game button, then press the controller button you want for it.",
                         0});
        for (size_t i = 0; i < kButtons.size(); ++i) {
          if (kButtons[i].bit != kPadStart && kButtons[i].bit != kPadBack) {
            rows_.push_back({Kind::kBinding, kButtons[i].name, static_cast<int>(i)});
          }
        }
        rows_.push_back({Kind::kAction, "Reset to defaults", kReset});
        break;
      default:
        rows_.push_back({Kind::kSection, "Display", 0});
        rows_.push_back({Kind::kChoice, nullptr, 0});
        rows_.push_back({Kind::kChoice, nullptr, 1});
        // Choice 14 (render resolution) is not shown until the menus scale with it.
        rows_.push_back({Kind::kChoice, nullptr, 2});
        rows_.push_back({Kind::kChoice, nullptr, 10});
        rows_.push_back({Kind::kChoice, nullptr, 11});
        rows_.push_back({Kind::kSection, "Image quality", 0});
        rows_.push_back({Kind::kChoice, nullptr, 3});
        rows_.push_back({Kind::kChoice, nullptr, 4});
        rows_.push_back({Kind::kChoice, nullptr, 9});
        rows_.push_back({Kind::kChoice, nullptr, 12});
        rows_.push_back({Kind::kChoice, nullptr, 13});
        rows_.push_back({Kind::kChoice, nullptr, 15});
        rows_.push_back({Kind::kChoice, nullptr, 8});
        if (restart_needed_) {
          rows_.push_back({Kind::kNote, "Some changes apply the next time the game starts.", 0});
        }
        break;
    }
    selectable_.clear();
    for (size_t i = 0; i < rows_.size(); ++i) {
      if (rows_[i].kind == Kind::kChoice || rows_[i].kind == Kind::kAction ||
          rows_[i].kind == Kind::kBinding) {
        selectable_.push_back(static_cast<int>(i));
      }
    }
    row_ = std::clamp(row_, 0, static_cast<int>(selectable_.size()) - 1);
  }

  /** The index of the setting's current value; numbers compare as numbers. */
  static int ChoiceIndex(const Choice& c) {
    const std::string now = SettingText(c.setting);
    double now_number = 0.0;
    const bool numeric = std::sscanf(now.c_str(), "%lf", &now_number) == 1;
    for (int i = 0; i < c.count; ++i) {
      double v = 0.0;
      if (now == c.values[i] ||
          (numeric && std::sscanf(c.values[i], "%lf", &v) == 1 && v == now_number)) {
        return i;
      }
    }
    return 0;
  }

  void ChangeChoice(int index, int dir) {
    const Choice& c = kChoices[index];
    const int i = (ChoiceIndex(c) + dir + c.count) % c.count;
    SetSetting(c.setting, c.values[i]);
    if (c.setting2) {
      SetSetting(c.setting2, c.values[i]);
    }
    changed_ = true;
    restart_needed_ = restart_needed_ || c.restart;
    if (std::string_view(c.setting) == "kfp.show_fps") {
      const bool on = i == 1;
      // Not while the UI is drawing its overlays (this runs in Draw): on its next task.
      REX_UI()->PostTask([on] { REX_UI()->ShowOverlay(kFpsOverlayName, on); });
    }
  }

  // --- painting --------------------------------------------------------------------------

  ImFont* Font() const { return g_font ? g_font : ImGui::GetFont(); }

  ImVec2 Measure(float size, const char* text) const {
    return Font()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
  }

  void Text(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const char* text) const {
    dl->AddText(Font(), size, pos, color, text);
  }

  /** Text with extra space between letters, like the app's section labels. */
  void Spaced(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const char* text,
              float spacing) const {
    char one[2] = {0, 0};
    for (const char* c = text; *c; ++c) {
      one[0] = *c;
      Text(dl, size, pos, color, one);
      pos.x += Measure(size, one).x + spacing;
    }
  }

  float RowHeight(const Row& r, float s) const {
    switch (r.kind) {
      case Kind::kSection: return 64 * s;
      case Kind::kNote: return 52 * s;
      case Kind::kChoice: return kChoices[r.index].help ? 104 * s : 84 * s;
      default: return 80 * s;
    }
  }

  void Paint(ImGuiIO& io, ImDrawList* dl) {
    const ImVec2 screen = io.DisplaySize;
    const float s = screen.y / 1080.0f;
    dl->AddRectFilled(ImVec2(0, 0), screen, Rgb(0, 0, 0, 150));

    const float w = std::min(1560 * s, screen.x - 60 * s);
    const float h = 960 * s;
    const ImVec2 p0((screen.x - w) * 0.5f, (screen.y - h) * 0.5f);
    const ImVec2 p1(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, kPanel, 32 * s);
    dl->AddRect(p0, p1, Rgb(70, 58, 42), 32 * s, 0, 2 * s);

    // Header: titles left, pill tabs right.
    const float pad = 48 * s;
    Text(dl, 50 * s, ImVec2(p0.x + pad, p0.y + 36 * s), kText, "Kung Fu Panda");
    Spaced(dl, 24 * s, ImVec2(p0.x + pad + 2 * s, p0.y + 96 * s), kAccent, "RECOMPILED", 9 * s);

    const float tab_h = 76 * s;
    const float tab_pad = 40 * s;
    float tabs_w = 0;
    float hint_w = Measure(24 * s, "L1").x + 40 * s;
    for (const char* name : kTabNames) {
      tabs_w += Measure(34 * s, name).x + tab_pad * 2;
    }
    const float bar_w = tabs_w + hint_w * 2 + 16 * s;
    ImVec2 b0(p1.x - pad - bar_w, p0.y + 40 * s);
    dl->AddRectFilled(b0, ImVec2(b0.x + bar_w, b0.y + tab_h + 16 * s), kTabBar, 48 * s);
    float x = b0.x + 8 * s;
    Text(dl, 24 * s, ImVec2(x + 20 * s, b0.y + 8 * s + (tab_h - 24 * s) * 0.5f), kTextFaint, "L1");
    x += hint_w;
    for (int i = 0; i < kTabCount; ++i) {
      const float tw = Measure(34 * s, kTabNames[i]).x + tab_pad * 2;
      const ImVec2 t0(x, b0.y + 8 * s);
      if (i == tab_) {
        dl->AddRectFilled(t0, ImVec2(x + tw, t0.y + tab_h), kAccent, 40 * s);
      }
      Text(dl, 34 * s, ImVec2(x + tab_pad, t0.y + (tab_h - 34 * s) * 0.5f),
           i == tab_ ? kOnAccent : kTextDim, kTabNames[i]);
      x += tw;
    }
    Text(dl, 24 * s, ImVec2(x + 20 * s, b0.y + 8 * s + (tab_h - 24 * s) * 0.5f), kTextFaint, "R1");

    // Body: one card, scrolled so the selected row shows.
    const ImVec2 c0(p0.x + pad, p0.y + 170 * s);
    const ImVec2 c1(p1.x - pad, p1.y - 96 * s);
    dl->AddRectFilled(c0, c1, kCard, 28 * s);
    const float view_h = c1.y - c0.y - 32 * s;
    float total = 0, sel_top = 0, sel_bottom = 0;
    for (size_t i = 0; i < rows_.size(); ++i) {
      const float rh = RowHeight(rows_[i], s);
      if (!selectable_.empty() && static_cast<int>(i) == selectable_[row_]) {
        sel_top = total;
        sel_bottom = total + rh;
      }
      total += rh;
    }
    float target = scroll_;
    if (sel_top - 80 * s < target) target = std::max(0.0f, sel_top - 80 * s);
    if (sel_bottom + 24 * s > target + view_h) target = sel_bottom + 24 * s - view_h;
    target = std::clamp(target, 0.0f, std::max(0.0f, total - view_h));
    scroll_ += (target - scroll_) * 0.35f;

    dl->PushClipRect(ImVec2(c0.x, c0.y + 8 * s), ImVec2(c1.x, c1.y - 8 * s), true);
    float y = c0.y + 16 * s - scroll_;
    const float inner_l = c0.x + 16 * s;
    const float inner_r = c1.x - 16 * s;
    ButtonMap map;
    {
      std::lock_guard lock(State().mutex);
      map = State().map;
    }
    for (size_t i = 0; i < rows_.size(); ++i) {
      const Row& r = rows_[i];
      const float rh = RowHeight(r, s);
      const bool selected = !selectable_.empty() && static_cast<int>(i) == selectable_[row_];
      const float tx = inner_l + 28 * s;
      if (selected) {
        dl->AddRectFilled(ImVec2(inner_l, y + 4 * s), ImVec2(inner_r, y + rh - 4 * s), kCardFocus,
                          20 * s);
        dl->AddRect(ImVec2(inner_l, y + 4 * s), ImVec2(inner_r, y + rh - 4 * s), kAccent, 20 * s,
                    0, 3 * s);
      }
      switch (r.kind) {
        case Kind::kSection:
          Spaced(dl, 24 * s, ImVec2(tx, y + 28 * s), kAccent, Upper(r.text).c_str(), 4 * s);
          break;
        case Kind::kNote:
          Text(dl, 26 * s, ImVec2(tx, y + 12 * s), kTextDim, r.text);
          break;
        case Kind::kAction:
          Text(dl, 34 * s, ImVec2(tx, y + (rh - 34 * s) * 0.5f), kText, r.text);
          break;
        case Kind::kChoice: {
          const Choice& c = kChoices[r.index];
          const float top = c.help ? y + 18 * s : y + (rh - 34 * s) * 0.5f;
          Text(dl, 34 * s, ImVec2(tx, top), kText, c.label);
          if (c.help) {
            Text(dl, 25 * s, ImVec2(tx, top + 44 * s), kTextDim, c.help);
          }
          const char* value = c.names[ChoiceIndex(c)];
          const float vw = 300 * s;
          const float vx = inner_r - 40 * s - vw;
          const float vy = y + (rh - 34 * s) * 0.5f;
          const ImU32 chevron = selected ? kAccent : kTextFaint;
          Text(dl, 40 * s, ImVec2(vx - 10 * s, vy - 4 * s), chevron, "<");
          Text(dl, 40 * s, ImVec2(vx + vw, vy - 4 * s), chevron, ">");
          const float tw = Measure(34 * s, value).x;
          Text(dl, 34 * s, ImVec2(vx + (vw - tw) * 0.5f + 12 * s, vy), kAccent, value);
          break;
        }
        case Kind::kBinding: {
          Text(dl, 34 * s, ImVec2(tx, y + (rh - 34 * s) * 0.5f), kText, r.text);
          std::string value;
          if (capturing_ == r.index) {
            value = "Press a button...";
          } else {
            const int p = IndexOfBit(map.PhysicalFor(kButtons[r.index].bit));
            value = p >= 0 ? kButtons[p].name : "None";
          }
          const ImVec2 vs = Measure(30 * s, value.c_str());
          const ImVec2 v1(inner_r - 28 * s, y + rh * 0.5f + 26 * s);
          const ImVec2 v0(v1.x - vs.x - 48 * s, y + rh * 0.5f - 26 * s);
          dl->AddRectFilled(v0, v1, kAccentDark, 18 * s);
          Text(dl, 30 * s, ImVec2(v0.x + 24 * s, y + (rh - 30 * s) * 0.5f), kAccent, value.c_str());
          break;
        }
      }
      y += rh;
    }
    dl->PopClipRect();

    // Footer: the controls.
    const char* hint = capturing_ >= 0 ? "Press a button to bind it      Select  Cancel"
                                       : "D-pad  Choose      A  Select      B  Close      L1 / R1  Tabs";
    const float hw = Measure(26 * s, hint).x;
    Text(dl, 26 * s, ImVec2((screen.x - hw) * 0.5f, p1.y - 64 * s), kTextFaint, hint);
  }

  static std::string Upper(const char* text) {
    std::string out(text);
    for (char& c : out) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
  }

  // --- input -----------------------------------------------------------------------------

  /** Returns false when the menu closed. */
  bool HandleInput(u16 nav) {
    if (nav == 0 || selectable_.empty()) {
      return true;
    }
    if (capturing_ >= 0) {
      // The next button pressed (other than Start/Select) becomes the binding.
      for (const ButtonInfo& b : kButtons) {
        if (nav & b.bit && b.bit != kPadStart && b.bit != kPadBack) {
          std::lock_guard lock(State().mutex);
          State().map.Bind(kButtons[capturing_].bit, b.bit);
          SetSetting("kfp.button_map", State().map.Format());
          changed_ = true;
          capturing_ = -1;
          return true;
        }
      }
      if (nav & kPadBack) {
        capturing_ = -1;  // Select cancels
      }
      return true;
    }
    if (nav & (kPadLeftShoulder | kPadRightShoulder)) {
      tab_ = (tab_ + ((nav & kPadLeftShoulder) ? kTabCount - 1 : 1)) % kTabCount;
      row_ = 0;
      scroll_ = 0.0f;
      return true;
    }
    const int count = static_cast<int>(selectable_.size());
    if (nav & kPadDPadUp) {
      row_ = (row_ + count - 1) % count;
    }
    if (nav & kPadDPadDown) {
      row_ = (row_ + 1) % count;
    }
    const Row& r = rows_[selectable_[row_]];
    if (!(r.kind == Kind::kAction && r.index == kQuit && (nav & kPadA))) {
      quit_armed_ = false;  // anything else cancels a half-done quit
    }
    if (r.kind == Kind::kChoice && (nav & (kPadDPadLeft | kPadDPadRight))) {
      ChangeChoice(r.index, (nav & kPadDPadLeft) ? -1 : 1);
    }
    if (nav & kPadB) {
      return false;
    }
    if (nav & kPadA) {
      switch (r.kind) {
        case Kind::kChoice:
          ChangeChoice(r.index, 1);
          break;
        case Kind::kBinding:
          capturing_ = r.index;
          break;
        case Kind::kAction:
          if (r.index == kResume) {
            return false;
          } else if (r.index == kQuit) {
            if (!quit_armed_) {
              quit_armed_ = true;
            } else {
              Quit();
              return false;
            }
          } else {
            std::lock_guard lock(State().mutex);
            State().map.Reset();
            SetSetting("kfp.button_map", "");
            changed_ = true;
          }
          break;
        default:
          break;
      }
    }
    return true;
  }

  /**
   * Saves, then asks the app to end the game: the game screen (KfpActivity) watches for this file
   * in the app's folder, next to kfp.toml, and goes back to the app's own screen.
   */
  void Quit() {
    Close();
    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::path(REX_PATHS().config_file.Get()).parent_path();
    if (std::FILE* f = std::fopen((dir / "quit_request").string().c_str(), "wb")) {
      std::fclose(f);
    }
  }

  void Close() {
    State().open.store(false);
    if (changed_) {
      changed_ = false;
      const auto path = REX_PATHS().config_file.Get();
      if (auto r = REX_SETTINGS().Save(path); !r) {
        std::fprintf(stderr, "kfp menu: saving the settings failed\n");
      }
    }
  }

  int tab_ = kTabGraphics;
  int row_ = 0;
  float scroll_ = 0.0f;
  int capturing_ = -1;
  bool quit_armed_ = false;
  bool changed_ = false;
  bool restart_needed_ = false;
  std::vector<Row> rows_;
  std::vector<int> selectable_;
};

/** The frame rate counter: the game's own frames per second, top left. */
class FpsDialog final : public rex::ui::DialogBase {
 public:
  bool WantsExclusiveInput() const override { return false; }
  bool NeedsContinuousPaint() const override { return true; }
  void OnShow() override { LoadFont(); }

  bool Draw(ImGuiIO& io) override {
    rex::gpu::IGraphicsSystem* graphics = REX_GRAPHICS();
    if (!graphics) {
      return true;
    }
    const rex::gpu::FrameStats stats = graphics->GetFrameStats();
    if (stats.frame_count == 0) {
      return true;
    }
    char text[48];
    std::snprintf(text, sizeof(text), "%.0f FPS  %.1f ms", stats.fps, stats.frame_time_ms);
    ImFont* font = g_font ? g_font : ImGui::GetFont();
    const float s = io.DisplaySize.y / 1080.0f;
    const float size = 30 * s;
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 p0(24 * s, 24 * s);
    const ImVec2 p1(p0.x + ts.x + 36 * s, p0.y + ts.y + 18 * s);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p0, p1, Rgb(20, 16, 12, 200), 14 * s);
    const ImU32 color = stats.fps >= 55 ? kAccent : stats.fps >= 28 ? Rgb(240, 160, 70)
                                                                   : Rgb(235, 90, 70);
    dl->AddText(font, size, ImVec2(p0.x + 18 * s, p0.y + 9 * s), color, text);
    return true;
  }
};

std::unique_ptr<rex::ui::IDialog> CreateFps(rex::ui::IUISystem&) {
  return std::make_unique<FpsDialog>();
}

std::unique_ptr<rex::ui::IDialog> CreateMenu(rex::ui::IUISystem&) {
  return std::make_unique<MenuDialog>();
}

}  // namespace

/** True for the studio logo movies and the copyright screen the game shows at start. */
static bool IsBootLogo(std::string_view path) {
  static constexpr std::string_view kLogos[] = {"movies\\atvi.wmv", "movies\\dw.wmv",
                                                "movies\\luxo_logo.wmv", "ui\\legalscreen.gfx"};
  for (std::string_view logo : kLogos) {
    if (path.size() < logo.size() + 1) {
      continue;
    }
    std::string_view tail = path.substr(path.size() - logo.size());
    char before = path[path.size() - logo.size() - 1];
    if ((before == '\\' || before == '/' || before == ':') &&
        std::equal(tail.begin(), tail.end(), logo.begin(), logo.end(), [](char a, char b) {
          a = a == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(a)));
          return a == b;
        })) {
      return true;
    }
  }
  return false;
}

rex::Result<void> RegisterMenuSettings(rex::ISettingsRegistry& settings) {
  return settings.Register(Settings());
}

i32 ShadowMapSize() { return Settings().shadow_map_size.Get(); }
i32 RenderScalePercent() { return Settings().render_scale.Get(); }
i32 ReflectionSize() { return Settings().reflection_size.Get(); }
i32 ShadowDistancePercent() { return Settings().shadow_distance.Get(); }
double FrameLimitForPacing() {
  // Called once a frame by the pacing hook; keeps the present thread's mode in step with the
  // option, which the menu can change during play.
  static int paced = -1;
  const bool smooth = Settings().smooth_frames.Get();
  if (paced != static_cast<int>(smooth)) {
    paced = smooth;
    SetSetting("gpu.title_paces_frames", smooth ? "true" : "false");
  }
  // The grass density is read by the renderer at each grass draw and can change during play.
  rex::kfp_grass_density.store(Settings().grass_density.Get(),
                                            std::memory_order_relaxed);
  return smooth ? std::strtod(SettingText("gpu.frame_limit").c_str(), nullptr) : 0.0;
}

rex::Result<void> InstallMenu() {
  // The game moves on when a logo movie is missing, so hiding the files skips them.
  rex::kernel::xboxkrnl::SetFileOpenFilter(Settings().skip_logos.Get() ? &IsBootLogo : nullptr);
  rex::kernel::xboxkrnl::SetFrontBufferScale(static_cast<u32>(Settings().render_scale.Get()));
  {
    std::lock_guard lock(State().mutex);
    State().map.Parse(Settings().button_map.Get());
  }
  static const bool opener_started = [] {
    std::thread(&OpenerThread).detach();
    return true;
  }();
  (void)opener_started;
  if (rex::hid::IInputSystem* input = REX_INPUT()) {
    input->SetPadFilter(&Filter);
  }
  if (rex::ui::IUISystem* ui = REX_UI()) {
    static constexpr rex::ui::OverlayConfig kOverlays[] = {
        // F10 on a keyboard opens and closes it too.
        {kOverlayName, {rex::VirtualKey::kF10, rex::KeyModifiers::kNone}, &CreateMenu},
        {kFpsOverlayName, {}, &CreateFps},
    };
    auto added = ui->AddOverlays(kOverlays);
    if (added && Settings().show_fps.Get()) {
      ui->PostTask([] { REX_UI()->ShowOverlay(kFpsOverlayName, true); });
    }
    return added;
  }
  return {};
}

}  // namespace kfp
