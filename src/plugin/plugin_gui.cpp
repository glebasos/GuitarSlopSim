#include "plugin_gui.h"

#include "core/acoustic_body.h"
#include "plugin_params.h"
#include "ui/fretboard.h"
#include "ui/setup_view.h"
#include "ui/tips.h"
#include "ui/tooltip.h"

#include <commdlg.h>
#include <windowsx.h>

#include <vector>

// Linked here, not in CMake: the same object goes into the CLAP, the VST3, the LV2 and its tool
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace pg::plugin {
namespace {

using namespace look;

constexpr float kW = static_cast<float>(PluginGui::kBaseW), kH = static_cast<float>(PluginGui::kBaseH);
constexpr float kMargin = 28.0f, kHeadH = 48.0f, kStageH = 256.0f, kTabsH = 40.0f;
constexpr float kStageY = kHeadH + kTabsH;      // the strings, on the pages that show them
constexpr float kPanelY = kStageY + kStageH;    // the controls below them
constexpr double kMinScale = 0.70, kMaxScale = 3.0;
constexpr UINT_PTR kTimer = 1;

enum Page { kPlaying, kGuitar, kOutput, kStrings, kBuild, kNumPages };
constexpr struct { Page page; const wchar_t *name, *about; } kPages[kNumPages] = { // left to right
    {kPlaying, L"Playing", L"How the guitar is played: picking, techniques, strumming and bending."},
    {kGuitar, L"Guitar", L"The controls on the guitar: pickups or microphones, neck, bridge and setup files."},
    {kStrings, L"Strings", L"Every string of this guitar: note, detune, gauge and material, plus the reference pitch and string wear."},
    {kBuild, L"Build", L"How this guitar is built: scale and action, woods and body size, or pickups and circuit."},
    {kOutput, L"Output", L"What leaves the plugin: line out or amp, room and level."}};

enum class What { None, Knob, Option, Select, Toggle, Page, GuitarMenu, GuitarPrev, GuitarNext, SetupOpen, SetupSave, IrLoad, IrClear };

struct Item {
    What what = What::None;
    RectF r;
    int id = -1;          // parameter
    double value = 0.0;   // Option: what it sets; Page: which
    std::wstring label;
    bool big = false;     // Option with a second line
    std::wstring sub;
};

struct Text { RectF r; std::wstring s; Type t; Col c; bool wrap; };

// What a parameter does; option = the value that an option button sets, or the current one
const wchar_t* aboutParam(int id, int option) {
    switch (id) {
    case kParamPluckStyle: return tips::pluck(option);
    case kParamPlayMode:   return tips::playMode(option);
    case kParamWheelMode:  return tips::wheel(option);
    case kParamPickupSel:  return tips::pickup(option);
    case kParamMicPreset:  return tips::mics(option);
    case kParamBodyOutput: return tips::soundFrom(option);
    case kParamElecOutput: return tips::output(option);
    case kParamTremolo:    return tips::bridge(option);
    case kParamTouch:      return tips::kTouch;
    case kParamHumanize:   return tips::kHumanize;
    case kParamPickPos:    return tips::kPickPos;
    case kParamPalmMute:   return tips::kPalmMute;
    case kParamPalmDistMm: return tips::kPalmDist;
    case kParamHarmonicQ:  return tips::kHarmNumber;
    case kParamHarmOffMm:  return tips::kHarmOffset;
    case kParamSlideMs:    return tips::kSlideMs;
    case kParamSqueak:     return tips::kSqueak;
    case kParamStrumMs:    return tips::kStrumMs;
    case kParamStrumAlt:   return tips::kStrumAlt;
    case kParamStrumKey:   return tips::kStrumKey;
    case kParamVibRateHz:  return tips::kVibrato;
    case kParamElecVol:    return tips::kVolume;
    case kParamElecTone:   return tips::kTone;
    case kParamTrebleBleed: return tips::kBleed;
    case kParamCableCapPf: return tips::kCable;
    case kParamPoleOffsetMm: return tips::kPoles;
    case kParamAmpLoad:    return tips::kLoad;
    case kParamFbRadius:   return tips::kFbRadius;
    case kParamFretless:   return tips::kFretless;
    case kParamNeckDeadSpots: return tips::kDeadSpots;
    case kParamAction:     return tips::kAction;
    case kParamHBridge:    return tips::kRocking;
    case kParamLineTrim:   return tips::kTrim;
    case kParamAmpGain:    return tips::kGain;
    case kParamAmpBass:    return tips::kBass;
    case kParamAmpMid:     return tips::kMid;
    case kParamAmpTreble:  return tips::kTreble;
    case kParamRoom:       return tips::kRoom;
    case kParamGainDb:     return tips::kMaster;
    default: return L"";
    }
}

bool logScale(int id) { return id == kParamStrumMs || id == kParamSlideMs || id == kParamAction || id == kParamCableCapPf; }
double toNorm(int id, double v) {
    const ParamDef& d = kParamDefs[id];
    return std::clamp(logScale(id) ? std::log(std::max(v, d.minV) / d.minV) / std::log(d.maxV / d.minV) : (v - d.minV) / (d.maxV - d.minV), 0.0, 1.0);
}
double fromNorm(int id, double t) {
    const ParamDef& d = kParamDefs[id];
    t = std::clamp(t, 0.0, 1.0);
    const double v = logScale(id) ? d.minV * std::pow(d.maxV / d.minV, t) : d.minV + (d.maxV - d.minV) * t;
    return d.stepped ? std::round(v) : v;
}
bool bipolar(int id) {
    return id == kParamGainDb || id == kParamHarmOffMm || id == kParamPoleOffsetMm || id == kParamAmpBass || id == kParamAmpMid ||
           id == kParamAmpTreble || id == kParamTouch;
}

std::wstring keyName(int k) {
    static const wchar_t* const kN[12] = {L"C", L"C#", L"D", L"D#", L"E", L"F", L"F#", L"G", L"G#", L"A", L"A#", L"B"};
    return kN[((k % 12) + 12) % 12] + std::to_wstring(k / 12 - 1);
}
std::wstring fileStem(const std::wstring& p) {
    const size_t a = p.find_last_of(L"\\/"), b = p.find_last_of(L'.');
    const size_t s = a == std::wstring::npos ? 0 : a + 1;
    return p.substr(s, b != std::wstring::npos && b > s ? b - s : std::wstring::npos);
}

HINSTANCE thisModule() {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thisModule), &m);
    return m;
}
int gWindowClassUsers = 0; // main thread only

} // namespace

struct PluginGui::Impl {
    explicit Impl(GuiLink& l) : link(l) {
        Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&gdip, &in, nullptr);
        // the CLAP and the VST3 may be loaded side by side: each module has its own class
        setupView.setRadiusChoices({kRadiusM + 1, std::end(kRadiusM)});
        className = L"PhysicalGuitarView" + std::to_wstring(reinterpret_cast<uintptr_t>(thisModule()));
        if (gWindowClassUsers++ == 0) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_DBLCLKS;
            wc.lpfnWndProc = proc;
            wc.hInstance = thisModule();
            wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512 /* arrow */));
            wc.lpszClassName = className.c_str();
            RegisterClassExW(&wc);
        }
    }
    ~Impl() {
        *alive = false;
        if (hwnd) DestroyWindow(hwnd);
        if (--gWindowClassUsers == 0) UnregisterClassW(className.c_str(), thisModule());
        freeBuffer();
        fonts.clear();
        Gdiplus::GdiplusShutdown(gdip);
    }

    GuiLink& link;
    ULONG_PTR gdip = 0;
    std::wstring className;
    HWND hwnd = nullptr;
    uint32_t pxW = kBaseW, pxH = kBaseH; // client size
    std::shared_ptr<bool> alive = std::make_shared<bool>(true); // a menu or dialog may outlive the window

    Fonts fonts;
    Fretboard board;
    std::vector<Item> items;
    std::vector<Text> texts;
    std::vector<float> dividers;
    int page = kPlaying;
    ui::SetupView setupView;    // the Strings and Build pages
    HWND focusBefore = nullptr; // had the keyboard before a value was typed
    float mx = -1, my = -1;
    Fretboard::Hit over{};
    bool tracking = false;
    Tooltip tooltip;

    enum class Drag { None, Param, Pick, Strum } drag = Drag::None;
    int dragId = -1, lastCourse = -1;
    double dragNorm = 0.0;
    float dragY = 0.0f;
    uint32_t ringing = 0;       // courses plucked with the mouse button still down

    double shown[kNumParams]{}; // parameter values on screen
    double pk[3]{};             // falling peaks: left, right, line
    ULONGLONG lastTick = 0;
    bool moving = false;
    std::wstring message;       // result of the last file action
    ULONGLONG messageUntil = 0;

    HDC memDc = nullptr;
    HBITMAP memBmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    int memW = 0, memH = 0;

    float scale() const { return std::min(static_cast<float>(pxW) / kW, static_cast<float>(pxH) / kH); }
    double p(int id) const { return link.param(id); }
    int pi(int id) const { return static_cast<int>(std::lround(link.param(id))); }
    InstrumentType inst() const { return static_cast<InstrumentType>(std::clamp(pi(kParamInstrument), 0, kNumInstruments - 1)); }

    // ------------------------------------------------------------------ layout
    void add(What what, float x, float y, float ww, float hh, int id, std::wstring label = {}, double value = 0.0) {
        Item it;
        it.what = what; it.r = RectF(x, y, ww, hh); it.id = id; it.label = std::move(label); it.value = value;
        items.push_back(std::move(it));
    }
    void head(float x, float y, float ww, const std::wstring& s) { texts.push_back({RectF(x, y, ww, 20), s, Type::Head, ink(), false}); }
    void note(float x, float y, float ww, float hh, const std::wstring& s, Col c = dim()) { texts.push_back({RectF(x, y, ww, hh), s, Type::Label, c, true}); }
    void options(int id, float x, float y, float ww, std::initializer_list<const wchar_t*> names, float hh = 28.0f) {
        const float each = ww / static_cast<float>(names.size());
        int k = 0;
        for (const wchar_t* n : names) { add(What::Option, x + each * static_cast<float>(k), y, each - 2, hh, id, n, k); ++k; }
    }
    void knobs(float x, float y, float step, std::initializer_list<std::pair<int, const wchar_t*>> list) {
        int k = 0;
        for (const auto& [id, n] : list) add(What::Knob, x + step * static_cast<float>(k++), y, step, Painter::kKnobH, id, n);
    }

    void layout() {
        items.clear();
        texts.clear();
        dividers.clear();
        const InstrumentType t = inst();
        const bool electric = isElectricInstrument(t);
        add(What::GuitarPrev, kMargin - 8, 10, 26, 28, kParamInstrument);
        add(What::GuitarNext, kMargin + 18, 10, 26, 28, kParamInstrument);
        add(What::GuitarMenu, kMargin + 52, 8, 270, 32, kParamInstrument, guitarTitle(static_cast<int>(t)));
        for (int k = 0; k < kNumPages; ++k) add(What::Page, kMargin - 10 + 84.0f * static_cast<float>(k), kHeadH + 6, 80, kTabsH - 6, -1, kPages[k].name, kPages[k].page);
        if (setupPage()) return; // drawn by setupView

        const float y = kPanelY + 12, yc = y + 28, yk = y + 74;
        const float a = kMargin, b = 454.0f, c = 892.0f;
        dividers = {434.0f, 874.0f};
        if (page == kPlaying) {
            head(a, y, 390, L"Picking hand");
            options(kParamPluckStyle, a, yc, 392, {L"Stiff pick", L"Pick", L"Nail", L"Flesh", L"Slap", L"Pop"});
            knobs(a - 2, yk, 79, {{kParamTouch, L"Touch"}, {kParamHumanize, L"Humanize"}, {kParamPickPos, L"Pick position"}, {kParamPalmMute, L"Palm mute"}, {kParamPalmDistMm, L"Palm distance"}});
            head(b, y, 390, L"Technique");
            static constexpr const wchar_t* kModes[kNumPlayModes] = {
                L"Normal", L"Legato", L"Tapping", L"Natural harmonic", L"Artificial harmonic", L"Pinch harmonic", L"Tapped harmonic",
                L"Fretted slide", L"Bottleneck", L"Dead note", L"Slap and pop", L"Body tap", L"Strum"};
            for (int k = 0; k < kNumPlayModes; ++k) {
                static constexpr float kX[3] = {-8.0f, 144.0f, 291.0f}, kWid[3] = {150.0f, 145.0f, 121.0f};
                add(What::Option, b + kX[k / 5], yc + 27.0f * static_cast<float>(k % 5), kWid[k / 5], 26, kParamPlayMode, kModes[k], k);
            }
            const auto m = static_cast<PlayMode>(pi(kParamPlayMode));
            const bool harm = m >= PlayMode::NaturalHarmonic && m <= PlayMode::TappedHarmonic;
            const bool slide = m == PlayMode::FrettedSlide || m == PlayMode::Bottleneck, strum = m == PlayMode::Strum;
            head(c, y, 84, harm ? L"Harmonic" : slide ? L"Slide" : strum ? L"Strum" : L"Bending");
            options(kParamWheelMode, c - 4, yc, 208, {L"Bend", L"Whammy", L"MPE"});
            if (harm) knobs(c - 8, yk, 70, {{kParamHarmonicQ, L"Number"}, {kParamHarmOffMm, L"Off node"}, {kParamVibRateHz, L"Vibrato"}});
            else if (slide) knobs(c - 8, yk, 70, {{kParamSlideMs, L"Slide time"}, {kParamSqueak, L"Squeak"}, {kParamVibRateHz, L"Vibrato"}});
            else if (strum) {
                knobs(c - 8, yk, 70, {{kParamStrumMs, L"Strum time"}, {kParamStrumKey, L"Strum key"}, {kParamVibRateHz, L"Vibrato"}});
                add(What::Toggle, c + 90, y - 3, 114, 26, kParamStrumAlt, L"Alternate");
            } else knobs(c - 8, yk, 70, {{kParamVibRateHz, L"Vibrato"}});
        } else if (page == kGuitar) {
            if (electric) {
                head(a, y, 390, L"Pickups and controls");
                options(kParamPickupSel, a, yc, 392, {L"Bridge", L"Bridge + mid", L"Middle", L"Mid + neck", L"Neck"});
                knobs(a - 2, yk, 79, {{kParamElecVol, L"Volume"}, {kParamElecTone, L"Tone"}, {kParamTrebleBleed, L"Treble bleed"}, {kParamCableCapPf, L"Cable"}, {kParamPoleOffsetMm, L"Pole offset"}});
            } else {
                head(a, y, 390, L"Sound from");
                options(kParamBodyOutput, a, yc, 392, {L"Microphones", L"Under-saddle pickup + IR"});
                if (pi(kParamBodyOutput) == 0) {
                    static constexpr const wchar_t* kMics[kNumVirtualMicPresets] = {L"Studio pair", L"Close, soundhole", L"Audience, 1 m", L"Player's ears", L"Wide spaced pair"};
                    for (int k = 0; k < kNumVirtualMicPresets; ++k)
                        add(What::Option, a + 131.0f * static_cast<float>(k % 3), yk + 4 + 32.0f * static_cast<float>(k / 3), 129, 28, kParamMicPreset, kMics[k], k);
                } else {
                    const std::string ir = link.irName();
                    note(a, yk + 8, 390, 20, ir.empty() ? std::wstring(L"No impulse response loaded: this is the bare pickup.") : wide(ir), ir.empty() ? dim() : ink());
                    add(What::IrLoad, a, yk + 36, 190, 30, -1, L"Load a WAV\u2026");
                    if (!ir.empty()) add(What::IrClear, a + 200, yk + 36, 100, 30, -1, L"Remove");
                }
            }
            head(b, y, 390, L"Neck and bridge");
            float yy = yc;
            if (electric) { add(What::Select, b - 4, yy, 290, 26, kParamTremolo, L"Bridge"); yy += 28; }
            add(What::Select, b - 4, yy, 290, 26, kParamFbRadius, L"Fretboard radius"); yy += 28;
            if (electric) { add(What::Select, b - 4, yy, 290, 26, kParamAmpLoad, L"Plugged into"); yy += 28; }
            add(What::Toggle, b - 4, yy, 290, 26, kParamFretless, L"Fretless"); yy += 28;
            if (electric) add(What::Toggle, b - 4, yy, 290, 26, kParamNeckDeadSpots, L"Neck dead spots");
            else add(What::Toggle, b - 4, yy, 290, 26, kParamHBridge, L"Bridge rocks sideways");
            knobs(b + 306, yc + 4, 84, {{kParamAction, L"String height"}});
            head(c, y, 200, L"Setup file");
            const std::string name = link.setupName();
            texts.push_back({RectF(c, yc, 200, 20), !name.empty() ? wide(name) : std::wstring(link.ownBuild() ? L"Your own strings or build" : L"Standard strings and build"), Type::Label, ink(), false});
            note(c, yc + 24, 200, 64, L"Strings and tuning are on the Strings page, woods, neck and pickups on the Build page.");
            add(What::SetupOpen, c, yk + 50, 96, 30, -1, L"Open\u2026");
            add(What::SetupSave, c + 104, yk + 50, 96, 30, -1, L"Save\u2026");
        } else {
            const bool amp = electric && pi(kParamElecOutput) == 1;
            if (electric) {
                head(a, y, 390, L"Main output");
                for (int k = 0; k < 2; ++k) {
                    add(What::Option, a + 196.0f * static_cast<float>(k), yc, 192, 54, kParamElecOutput, k ? L"Amp" : L"Line out", k);
                    items.back().big = true;
                    items.back().sub = k ? L"built-in amp and speaker" : L"dry, for an amp sim";
                }
                note(a, yc + 70, 390, 56, amp ? L"The second output, Line Out (DI), still carries the dry signal: you can feed an amp sim from it at the same time."
                                              : L"The signal at the guitar's jack, with nothing after it. Put an amp sim next in the chain.");
                head(b, y, 390, amp ? L"Amp" : L"Level");
                if (amp) knobs(b - 14, yc + 14, 69, {{kParamAmpGain, L"Gain"}, {kParamAmpBass, L"Bass"}, {kParamAmpMid, L"Mid"}, {kParamAmpTreble, L"Treble"}, {kParamRoom, L"Room"}, {kParamGainDb, L"Output"}});
                else knobs(b - 14, yc + 14, 84, {{kParamLineTrim, L"Line trim"}, {kParamGainDb, L"Output"}});
            } else {
                head(a, y, 390, L"Room and level");
                knobs(a - 14, yc + 14, 84, {{kParamRoom, L"Room"}, {kParamGainDb, L"Output"}});
                note(b, yc, 390, 56, L"You hear the microphones or the pickup chosen on the Guitar page. The amp and the line out belong to the electric guitars and basses.");
            }
            head(c, y, 200, L"Peak");
        }
    }

    // ------------------------------------------------------------------ the Strings and Build pages
    bool setupPage() const { return page == kStrings || page == kBuild; }
    ui::GuitarSetup currentSetup() const {
        ui::GuitarSetup s;
        s.instrument = static_cast<int>(inst());
        for (int c = 0; c < kMaxStrings; ++c) s.notes[static_cast<size_t>(c)] = link.openNote(c);
        s.build = link.build();
        s.fretboardRadiusM = kRadiusM[std::clamp(pi(kParamFbRadius), 0, 4)];
        s.tremolo = pi(kParamTremolo);
        s.fretless = p(kParamFretless) > 0.5;
        return s;
    }
    void commitSetup() {
        const ui::GuitarSetup s = setupView.setup();
        if (s.instrument != static_cast<int>(inst())) return; // edited for a guitar that is gone
        link.setBuild(s.build, s.notes);
        int radius = 0;
        for (int k = 1; k < 5; ++k) if (std::abs(kRadiusM[k] - s.fretboardRadiusM) < 1e-6) radius = k;
        const std::pair<int, int> own[] = {{kParamFbRadius, radius}, {kParamTremolo, s.tremolo}, {kParamFretless, s.fretless ? 1 : 0}};
        for (const auto& [id, v] : own) if (pi(id) != v) setOnce(id, v);
        redraw();
    }
    // Finishes what is being typed or dragged and applies it now
    void settleSetup() {
        setupView.leave();
        if (setupView.flush()) commitSetup();
        syncFocus();
    }
    // The keyboard belongs to the window only while a value is typed; then the host gets it back
    void syncFocus() {
        if (!hwnd) return;
        if (setupView.isEditing()) {
            if (GetFocus() != hwnd) focusBefore = SetFocus(hwnd);
        } else if (GetFocus() == hwnd) {
            SetFocus(focusBefore && IsWindow(focusBefore) ? focusBefore : GetParent(hwnd));
            focusBefore = nullptr;
        }
    }
    static int unit(float v) { return static_cast<int>(std::floor(v)); }
    void setupDown(float x, float y, bool right) {
        const auto life = alive;
        const auto act = setupView.onMouseDown(hwnd, unit(x), unit(y), right);
        if (!*life) return; // closed while a menu was up
        using SA = ui::SetupAction;
        if (act != SA::None && setupView.flush()) commitSetup();
        if (act == SA::LoadPreset) openSetup();
        else if (act == SA::SavePreset) saveSetup();
        else if (act == SA::Strum) link.strumOpen(kStroke + 0.05);
        if (*life) redraw();
    }

    const Item* itemAt(float x, float y) const {
        for (const Item& it : items) if (in(it.r, x, y)) return &it;
        return nullptr;
    }

    void syncBoard() { board.setView(RectF(kMargin, kStageY + 6, kW - 2 * kMargin, kStageH - 12), static_cast<int>(inst())); }

    // ------------------------------------------------------------------ painting
    void freeBuffer() {
        if (memDc) {
            if (oldBmp) SelectObject(memDc, oldBmp);
            DeleteDC(memDc);
        }
        if (memBmp) DeleteObject(memBmp);
        memDc = nullptr; memBmp = nullptr; oldBmp = nullptr; memW = memH = 0;
    }
    bool ensureBuffer(HDC ref) {
        if (memDc && memW == static_cast<int>(pxW) && memH == static_cast<int>(pxH)) return true;
        freeBuffer();
        memDc = CreateCompatibleDC(ref);
        memBmp = CreateCompatibleBitmap(ref, static_cast<int>(pxW), static_cast<int>(pxH));
        if (!memDc || !memBmp) { freeBuffer(); return false; }
        oldBmp = SelectObject(memDc, memBmp);
        memW = static_cast<int>(pxW); memH = static_cast<int>(pxH);
        return true;
    }

    void paint(HDC hdc, const RECT* clip) {
        layout();
        syncBoard();
        const float s = scale();
        const bool liveOnly = clip && clip->bottom <= std::ceil(liveBottom() * s);
        Gdiplus::Graphics g(hdc);
        if (clip) g.SetClip(Gdiplus::Rect(clip->left, clip->top, clip->right - clip->left, clip->bottom - clip->top));
        g.Clear(ground());
        g.ScaleTransform(s, s);
        Painter pt(g, fonts);
        paintHeader(pt);
        if (setupPage()) {
            if (!liveOnly) paintSetup(pt, s);
        } else {
            paintStage(pt);
            if (!liveOnly) paintPanel(pt);
        }
        tooltip.paint(pt, RectF(0, 0, kW, kH));
        if (liveOnly) return;
        const bool all = !clip || (clip->left <= 0 && clip->top <= 0 && clip->right >= static_cast<LONG>(pxW) && clip->bottom >= static_cast<LONG>(pxH));
        if (all) for (int k = 0; k < kNumParams; ++k) shown[k] = p(k); // else the timer still has to repaint the rest
    }

    // Down to here everything may change while the strings ring
    float liveBottom() const { return setupPage() ? kHeadH : kPanelY; }
    static bool inHeader(const Item& it) { return it.r.Y < kStageY; }
    void paintSetup(Painter& pt, float s) {
        setupView.sync(currentSetup());
        pt.flush();
        HDC dc = pt.g.GetHDC();
        if (!dc) return;
        setupView.paint(dc, RECT{0, static_cast<LONG>(kStageY), static_cast<LONG>(kW), static_cast<LONG>(kH)}, fonts,
                        page == kStrings ? ui::SetupView::Page::Strings : ui::SetupView::Page::Build, s);
        pt.g.ReleaseHDC(dc);
    }
    St stateOf(const Item& it) const {
        St st;
        st.active = drag == Drag::Param && it.what == What::Knob && it.id == dragId;
        st.hover = st.active || (drag == Drag::None && in(it.r, mx, my));
        return st;
    }

    void paintHeader(Painter& pt) {
        for (const Item& it : items) if (inHeader(it)) paintItem(pt, it);
        const float x = kW - kMargin - 190;
        for (int k = 0; k < 2; ++k) pt.meterBar(RectF(x, 18.0f + 7.0f * static_cast<float>(k), 190, 5), pk[k]);
        const double dB = 20.0 * std::log10(std::max({1e-6, pk[0], pk[1]}));
        pt.hline(0, kW, kStageY - 1);
        pt.text(RectF(450, kHeadH + 4, kW - kMargin - 450, kTabsH - 6), helpLine(), Type::Label, !message.empty() ? ink() : dim(), Align::Right);
        pt.text(RectF(x - 96, 12, 84, 24), dB < -59.0 ? std::wstring(L"silent") : fmt(L"%.0f dBFS", dB), Type::Label, dB > -0.1 ? red() : dim(), Align::Right);
    }

    // Fret where course c is stopped while it rings, else 0
    int soundingFret(const GuiVis& v, int c) const {
        if (v.strings.frame == 0 || v.strings.numCourses != board.courses() || v.energy[c] <= VibrationMeter::kRinging) return 0;
        for (int k = 0; k < v.strings.numStrings; ++k)
            if (v.strings.courseOf[k] == c) {
                if (v.strings.str[k].muted && static_cast<PlayMode>(pi(kParamPlayMode)) != PlayMode::DeadNote) return 0; // let go, only dying away
                return std::max(0, v.strings.str[k].speakingFret);
            }
        return 0;
    }

    void paintStage(Painter& pt) {
        bool fresh = false;
        const GuiVis& v = link.vis(fresh);
        Fretboard::Live live;
        live.vis = &v.strings;
        if (v.strings.frame > 0 && v.strings.numCourses == board.courses()) live.energy = v.energy;
        live.pickPos = p(kParamPickPos);
        live.palmMute = p(kParamPalmMute);
        live.selector = pi(kParamPickupSel);
        live.fretless = p(kParamFretless) > 0.5;
        live.hint = L"drag across the strings here to strum";
        for (int c = 0; c < board.courses(); ++c) {
            live.openNotes[static_cast<size_t>(c)] = keyName(link.openNote(c));
            live.frets[static_cast<size_t>(c)] = soundingFret(v, c);
        }
        board.paint(pt, live);
    }

    std::wstring valueText(int id) const {
        const double v = p(id);
        switch (id) {
        case kParamTouch: return std::abs(v - 0.5) < 0.02 ? std::wstring(L"Normal") : fmt(v < 0.5 ? L"Softer %.0f" : L"Firmer %.0f", std::abs(v - 0.5) * 200.0);
        case kParamPickPos: return fmt(v > 0.89 ? L"Bridge %.0f" : v < 0.74 ? L"Neck %.0f" : L"%.0f%%", 100.0 * v);
        case kParamGainDb: case kParamLineTrim: return std::abs(v) < 0.05 ? std::wstring(L"0 dB") : fmt(v < 0 ? L"\u2212%.1f dB" : L"+%.1f dB", std::abs(v));
        case kParamPoleOffsetMm: case kParamHarmOffMm: return std::abs(v) < 0.005 ? std::wstring(L"0 mm") : fmt(v < 0 ? L"\u2212%.2f mm" : L"+%.2f mm", std::abs(v));
        case kParamTrebleBleed: return v < 1.0 ? std::wstring(L"Off") : fmt(L"%.0f pF", v);
        case kParamHarmonicQ: return std::to_wstring(pi(id));
        case kParamAmpGain: case kParamAmpBass: case kParamAmpMid: case kParamAmpTreble: return fmt(L"%.1f", 10.0 * v);
        case kParamAction: return fmt(L"\u00D7%.2f", v);
        case kParamFbRadius: return pi(id) == 0 ? std::wstring(L"As built") : wide(link.paramText(id, v));
        case kParamAmpLoad: return pi(id) ? L"68 k\u03A9 (low input)" : L"1 M\u03A9";
        default: return wide(link.paramText(id, v));
        }
    }

    void paintPanel(Painter& pt) {
        for (float x : dividers) pt.vline(x, kPanelY + 14, kH - 20);
        for (const Text& t : texts) { if (t.wrap) pt.wrapped(t.r, t.s, t.t, t.c); else pt.text(t.r, t.s, t.t, t.c); }
        for (const Item& it : items) if (!inHeader(it)) paintItem(pt, it);
        if (page != kOutput) return;
        const float x = 892.0f, y = kPanelY + 40;
        const bool electric = isElectricInstrument(inst());
        const double main = 20.0 * std::log10(std::max({1e-6, pk[0], pk[1]})), di = 20.0 * std::log10(std::max(1e-6, pk[2]));
        auto line = [&](float yy, const wchar_t* n, double dB) {
            pt.text(RectF(x, yy, 110, 22), n, Type::Label, soft());
            pt.text(RectF(x + 60, yy, 140, 22), dB < -59.0 ? std::wstring(L"silent") : fmt(L"%.1f dBFS", dB), Type::Label, dB > -0.1 ? red() : ink(), Align::Right);
        };
        line(y, L"Main output", main);
        if (electric) line(y + 26, L"Line out (DI)", di);
        if (std::max(main, electric ? di : main) > -0.1) pt.wrapped(RectF(x, y + 58, 200, 40), L"Clipping: turn the output or the trim down.", Type::Label, red());
    }

    std::wstring helpLine() const {
        using Part = Fretboard::Part;
        if (!message.empty()) return message;
        if (drag == Drag::Pick || over.part == Part::Pick) return L"Drag the marker to where the strings should be struck: bright near the bridge, round near the neck";
        if (over.part == Part::Fret)
            return keyName(link.openNote(over.course) + over.fret) + (over.fret ? L", fret " + std::to_wstring(over.fret) : std::wstring(L", open string")) + L". Hold to let it ring";
        if (over.part == Part::Strings) return L"Drag across the strings to strum";
        return {};
    }

    // What the control under the mouse does
    Tip tipNow() const {
        const Item* it = drag == Drag::None ? itemAt(mx, my) : nullptr;
        if (!it && setupPage()) return setupView.tip();
        if (!it) return {};
        Tip t;
        t.at = it->r;
        t.title = it->label;
        switch (it->what) {
        case What::GuitarMenu: t.text = tips::guitar(pi(kParamInstrument)); t.how = L"Click to choose another guitar"; break;
        case What::GuitarPrev: t.title = L"Previous guitar"; t.text = L"Goes to the guitar before this one in the list."; break;
        case What::GuitarNext: t.title = L"Next guitar"; t.text = L"Goes to the guitar after this one in the list."; break;
        case What::Page:
            for (const auto& k : kPages) if (k.page == static_cast<int>(it->value)) t.text = k.about;
            break;
        case What::SetupOpen: t.title = L"Open setup"; t.text = L"Opens a guitar saved by the app or by this plugin: strings, tuning, woods, pickups and settings."; break;
        case What::SetupSave: t.title = L"Save setup"; t.text = L"Saves this guitar with all its settings. The app can open the file too."; break;
        case What::IrLoad: t.title = L"Body impulse response"; t.text = tips::kLoadIr; break;
        case What::IrClear: t.title = L"Remove"; t.text = L"Takes the impulse response out: you hear the bare pickup."; break;
        case What::Knob: t.text = aboutParam(it->id, 0); t.how = tips::kKnobHow; break;
        case What::Option:
            t.text = aboutParam(it->id, static_cast<int>(it->value));
            if (it->id == kParamPlayMode) t.how = L"The key next to the name switches to it while you play";
            break;
        case What::Select: case What::Toggle: t.text = aboutParam(it->id, pi(it->id)); t.how = tips::kChoiceHow; break;
        case What::None: break;
        }
        return t;
    }

    void paintItem(Painter& pt, const Item& it) {
        const St st = stateOf(it);
        switch (it.what) {
        case What::GuitarPrev: case What::GuitarNext:
            if (st.hover) pt.round(it.r, 3, raised());
            pt.arrow(it.r.X + 0.5f * it.r.Width, it.r.Y + 0.5f * it.r.Height, it.what == What::GuitarPrev ? 1 : 2, st.hover ? amber() : soft(), 5.0f);
            break;
        case What::GuitarMenu:
            pt.text(it.r, it.label, Type::Title, ink());
            pt.arrow(it.r.X + pt.width(it.label, Type::Title) + 16, it.r.Y + 0.5f * it.r.Height + 1, 0, st.hover ? amber() : dim(), 4.5f);
            break;
        case What::Page: pt.tab(it.r, it.label, page == static_cast<int>(it.value), st); break;
        case What::Knob:
            pt.knob(it.r, it.label, valueText(it.id), toNorm(it.id, p(it.id)), toNorm(it.id, kParamDefs[it.id].defV), bipolar(it.id), st);
            break;
        case What::Option: {
            const bool on = pi(it.id) == static_cast<int>(it.value);
            if (it.big) {
                pt.option(it.r, L"", on, st);
                pt.text(RectF(it.r.X, it.r.Y + 8, it.r.Width, 20), it.label, Type::Head, on ? ink() : soft(), Align::Centre);
                pt.text(RectF(it.r.X, it.r.Y + 29, it.r.Width, 16), it.sub, Type::Small, on ? soft() : dim(), Align::Centre);
            } else if (it.id == kParamPlayMode) { // name left, its key right
                pt.option(it.r, L"", on, st);
                pt.text(RectF(it.r.X + 8, it.r.Y, it.r.Width - 8, it.r.Height), it.label, Type::Label, on || st.hover ? ink() : soft());
                pt.text(RectF(it.r.X, it.r.Y, it.r.Width - 7, it.r.Height), keyName(keyswitchBaseFor(link.openNote(0)) + static_cast<int>(it.value)),
                        Type::Small, on ? soft() : dim(), Align::Right);
            } else {
                pt.option(it.r, it.label, on, st);
            }
            break;
        }
        case What::Select: pt.select(it.r, it.label, valueText(it.id), st); break;
        case What::Toggle: pt.toggle(it.r, it.label, p(it.id) > 0.5, st); break;
        case What::SetupOpen: case What::SetupSave: case What::IrLoad: case What::IrClear: pt.button(it.r, it.label, st); break;
        case What::None: break;
        }
    }

    // ------------------------------------------------------------------ actions
    void redraw() { if (hwnd) InvalidateRect(hwnd, nullptr, FALSE); }
    void redrawLive() {
        if (!hwnd) return;
        const RECT r{0, 0, static_cast<LONG>(pxW), static_cast<LONG>(liveBottom() * scale())};
        InvalidateRect(hwnd, &r, FALSE);
    }
    void say(std::wstring s) { message = std::move(s); messageUntil = GetTickCount64() + 5000; redraw(); }
    void setOnce(int id, double v) {
        link.beginEdit(id);
        link.setParam(id, std::clamp(v, kParamDefs[id].minV, kParamDefs[id].maxV));
        link.endEdit(id);
        redraw();
    }
    void stepGuitar(int dir) {
        int at = 0;
        for (int k = 0; k < kNumInstruments; ++k) if (kGuitarOrder[k] == static_cast<int>(inst())) at = k;
        setOnce(kParamInstrument, kGuitarOrder[(at + dir + kNumInstruments) % kNumInstruments]);
    }
    int menuAt(const RectF& r, HMENU m) {
        const float s = scale();
        POINT q{static_cast<LONG>(r.X * s), static_cast<LONG>((r.Y + r.Height) * s)};
        ClientToScreen(hwnd, &q);
        const auto life = alive;
        const int k = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, q.x, q.y, 0, hwnd, nullptr);
        DestroyMenu(m);
        return *life ? k : -1;
    }
    void guitarMenu(const RectF& r) {
        HMENU m = CreatePopupMenu();
        for (int k = 0; k < kNumInstruments; ++k) {
            if (k == 4 || k == 8) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            const int i = kGuitarOrder[k];
            AppendMenuW(m, MF_STRING | (i == static_cast<int>(inst()) ? MF_CHECKED : 0u), static_cast<UINT_PTR>(i) + 1, guitarTitle(i));
        }
        const int k = menuAt(r, m);
        if (k > 0) setOnce(kParamInstrument, k - 1);
    }
    void selectMenu(const Item& it) {
        const ParamDef& d = kParamDefs[it.id];
        HMENU m = CreatePopupMenu();
        const int lo = static_cast<int>(d.minV), hi = static_cast<int>(d.maxV);
        for (int v = lo; v <= hi; ++v) {
            const std::wstring s = it.id == kParamFbRadius && v == 0 ? std::wstring(L"As built")
                                 : it.id == kParamAmpLoad ? std::wstring(v ? L"68 k\u03A9 (low input)" : L"1 M\u03A9") : wide(link.paramText(it.id, v));
            AppendMenuW(m, MF_STRING | (v == pi(it.id) ? MF_CHECKED : 0u), static_cast<UINT_PTR>(v - lo) + 1, s.c_str());
        }
        const int k = menuAt(it.r, m);
        if (k > 0) setOnce(it.id, lo + k - 1);
    }

    // Returns false when cancelled, or when the window went away meanwhile
    bool askFile(bool save, const wchar_t* filter, const wchar_t* ext, const std::wstring& suggested, std::wstring& path) {
        std::vector<wchar_t> buf(4096, L'\0');
        std::copy_n(suggested.begin(), std::min<size_t>(suggested.size(), 1000), buf.begin());
        OPENFILENAMEW o{};
        o.lStructSize = sizeof(o);
        o.hwndOwner = GetAncestor(hwnd, GA_ROOT);
        o.lpstrFilter = filter;
        o.lpstrFile = buf.data();
        o.nMaxFile = static_cast<DWORD>(buf.size());
        o.lpstrDefExt = ext;
        o.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST : OFN_FILEMUSTEXIST);
        const auto life = alive;
        const BOOL ok = save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o);
        if (!*life || !ok) return false;
        path = buf.data();
        return true;
    }
    void openSetup() {
        std::wstring path;
        if (!askFile(false, L"Guitar setup (*.json)\0*.json\0All files\0*.*\0", L"json", L"", path)) return;
        std::string err;
        if (link.loadSetup(narrow(path), err)) say(L"Opened " + fileStem(path));
        else say(L"Could not open " + fileStem(path) + L": " + wide(err));
    }
    void saveSetup() {
        std::wstring path;
        std::string cur = link.setupName();
        if (cur.ends_with(GuiLink::kEdited)) cur.resize(cur.size() - std::strlen(GuiLink::kEdited));
        if (!askFile(true, L"Guitar setup (*.json)\0*.json\0", L"json", cur.empty() ? std::wstring(guitarShort(static_cast<int>(inst()))) : wide(cur), path)) return;
        std::string err;
        if (link.saveSetup(narrow(path), err)) say(L"Saved " + fileStem(path));
        else say(L"Could not save: " + wide(err));
    }
    void openIr() {
        std::wstring path;
        if (!askFile(false, L"Impulse response (*.wav)\0*.wav\0All files\0*.*\0", L"wav", L"", path)) return;
        std::string err;
        if (link.loadIr(narrow(path), err)) say(L"Loaded " + fileStem(path));
        else say(L"Could not load " + fileStem(path) + L": " + wide(err));
    }

    // ------------------------------------------------------------------ mouse
    static constexpr double kStroke = 0.68;
    void startParam(int id, float y) {
        drag = Drag::Param;
        dragId = id;
        dragNorm = toNorm(id, p(id));
        dragY = y;
        SetCapture(hwnd);
        link.beginEdit(id);
        redraw();
    }
    void pluck(int course, int fret) {
        link.pluck(course, fret, kStroke);
        ringing |= 1u << course;
    }
    int fretNow(int c) {
        bool fresh = false;
        return soundingFret(link.vis(fresh), c);
    }

    Fretboard::Hit boardHit(float x, float y) const { return setupPage() ? Fretboard::Hit{} : board.hit(x, y, p(kParamPickPos)); }

    void down(float x, float y, bool twice) {
        using Part = Fretboard::Part;
        mx = x; my = y;
        tooltip.dismiss();
        endDrag();
        layout();
        if (setupPage()) {
            if (y >= kStageY) { setupDown(x, y, false); return; }
            settleSetup(); // before the page or the guitar changes
        }
        syncBoard();
        const auto h = boardHit(x, y);
        switch (h.part) {
        case Part::Pick:
            if (twice) { setOnce(kParamPickPos, kParamDefs[kParamPickPos].defV); return; }
            drag = Drag::Pick;
            dragId = kParamPickPos;
            SetCapture(hwnd);
            link.beginEdit(kParamPickPos);
            redraw();
            return;
        case Part::Fret: case Part::Strings:
            drag = Drag::Strum;
            lastCourse = h.course;
            SetCapture(hwnd);
            pluck(h.course, h.part == Part::Fret ? h.fret : fretNow(h.course));
            return;
        case Part::None: break;
        }
        const Item* f = itemAt(x, y);
        if (!f) return;
        const Item it = *f; // menus and dialogs below may rebuild the list
        switch (it.what) {
        case What::Knob: if (twice) setOnce(it.id, kParamDefs[it.id].defV); else startParam(it.id, y); break;
        case What::Option: setOnce(it.id, it.value); break;
        case What::Toggle: setOnce(it.id, p(it.id) > 0.5 ? 0.0 : 1.0); break;
        case What::Select: selectMenu(it); break;
        case What::Page: page = static_cast<int>(it.value); redraw(); break;
        case What::GuitarMenu: guitarMenu(it.r); break;
        case What::GuitarPrev: stepGuitar(-1); break;
        case What::GuitarNext: stepGuitar(1); break;
        case What::SetupOpen: openSetup(); break;
        case What::SetupSave: saveSetup(); break;
        case What::IrLoad: openIr(); break;
        case What::IrClear: link.clearIr(); redraw(); break;
        case What::None: break;
        }
    }
    void move(float x, float y, bool fine) {
        using Part = Fretboard::Part;
        mx = x; my = y;
        if (!tracking) {
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, hwnd, 0};
            tracking = TrackMouseEvent(&t) != 0;
        }
        if (drag == Drag::Param) {
            dragNorm = std::clamp(dragNorm + (dragY - y) / (fine ? 1000.0 : 190.0), 0.0, 1.0);
            dragY = y;
            link.setParam(dragId, fromNorm(dragId, dragNorm));
            redraw();
            return;
        }
        if (drag == Drag::Pick) {
            link.setParam(kParamPickPos, std::clamp(board.posAt(x), kParamDefs[kParamPickPos].minV, kParamDefs[kParamPickPos].maxV));
            redraw();
            return;
        }
        if (setupPage()) setupView.onMouseMove(unit(x), unit(y));
        const auto h = boardHit(x, y);
        if (drag == Drag::Strum) {
            const bool onNeck = h.part == Part::Fret;
            if ((onNeck || h.part == Part::Strings) && h.course != lastCourse) {
                const int dir = h.course > lastCourse ? 1 : -1; // play every string a quick mouse crossed
                for (int c = lastCourse + dir;; c += dir) {
                    pluck(c, onNeck ? h.fret : fretNow(c));
                    if (c == h.course) break;
                }
                lastCourse = h.course;
            }
        }
        over = h;
        redraw();
    }
    void endDrag() {
        if (drag == Drag::Param || drag == Drag::Pick) link.endEdit(dragId);
        for (int c = 0; c < kMaxStrings; ++c) if (ringing & (1u << c)) link.releaseString(c);
        ringing = 0;
        if (drag != Drag::None) { drag = Drag::None; redraw(); }
    }
    void rightDown(float x, float y) { // back to the default
        tooltip.dismiss();
        layout();
        if (setupPage() && y >= kStageY) { setupDown(x, y, true); return; }
        const Item* it = itemAt(x, y);
        if (it && it->id >= 0 && it->id != kParamInstrument) setOnce(it->id, kParamDefs[it->id].defV);
    }
    bool wheel(float x, float y, int delta, bool fine) {
        using Part = Fretboard::Part;
        if (setupPage()) {
            if (setupView.isDragging() || !setupView.onMouseWheel(unit(x), unit(y), delta, fine)) return false;
            tooltip.dismiss();
            redraw();
            return true;
        }
        layout();
        syncBoard();
        int id = -1;
        const auto h = boardHit(x, y);
        if (h.part == Part::Pick) id = kParamPickPos;
        else if (const Item* it = itemAt(x, y); it && it->what == What::Knob) id = it->id;
        if (id < 0 || drag != Drag::None) return false;
        const double n = delta / static_cast<double>(WHEEL_DELTA);
        setOnce(id, kParamDefs[id].stepped ? std::round(p(id)) + (n > 0 ? 1.0 : -1.0) : fromNorm(id, toNorm(id, p(id)) + n * (fine ? 0.005 : 0.02)));
        return true;
    }

    // ~30 times a second: repaint only what changed
    void tick() {
        const ULONGLONG now = GetTickCount64();
        const double dt = lastTick ? std::min(1.0, static_cast<double>(now - lastTick) * 1e-3) : 0.0;
        lastTick = now;
        double n[3] = {};
        link.takePeaks(n[0], n[1], n[2]);
        bool meters = false;
        for (int k = 0; k < 3; ++k) {
            const double v = std::max(n[k], pk[k] * std::pow(10.0, -dt)); // falls 20 dB/s
            meters |= v > 1e-3 || pk[k] > 1e-3;
            pk[k] = v > 1e-3 ? v : 0.0;
        }
        if (setupView.takeCommit()) commitSetup();
        if (setupPage() && setupView.sync(currentSetup())) redraw(); // the host loaded another state
        if (tooltip.track(tipNow(), now)) redraw();
        if (!IsWindowVisible(hwnd)) return;
        if (!message.empty() && now > messageUntil) { message.clear(); redraw(); }
        for (int k = 0; k < kNumParams; ++k) if (std::abs(shown[k] - p(k)) > 1e-9) { redraw(); return; }
        if (meters && page == kOutput) { redraw(); return; }
        bool fresh = false;
        const GuiVis& v = link.vis(fresh);
        bool ring = false;
        for (double e : v.energy) ring |= e > 1e-8;
        if (meters || (fresh && !setupPage() && (ring || moving))) redrawLive();
        moving = ring;
    }

    static LRESULT CALLBACK proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        return self ? self->handle(wnd, msg, wp, lp) : DefWindowProcW(wnd, msg, wp, lp);
    }
    LRESULT handle(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        const float s = scale();
        const float x = static_cast<float>(GET_X_LPARAM(lp)) / s, y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
        switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(wnd, &ps);
            if (ensureBuffer(dc)) {
                paint(memDc, &ps.rcPaint);
                const RECT& r = ps.rcPaint;
                BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, memDc, r.left, r.top, SRCCOPY);
            }
            EndPaint(wnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(wp), nullptr); return 0;
        case WM_TIMER: tick(); return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: down(x, y, msg == WM_LBUTTONDBLCLK); return 0;
        case WM_RBUTTONDOWN: rightDown(x, y); return 0;
        case WM_LBUTTONUP:
            endDrag();
            if (setupView.isDragging()) { setupView.onMouseUp(); redraw(); }
            if (GetCapture() == wnd) ReleaseCapture();
            syncFocus();
            return 0;
        case WM_CAPTURECHANGED:
            endDrag();
            if (setupView.isDragging()) setupView.leave();
            return 0;
        // the keyboard, while a value is typed on the Strings or Build page
        case WM_GETDLGCODE: if (setupView.isEditing()) return DLGC_WANTALLKEYS; break;
        case WM_KEYDOWN: if (!setupView.isEditing()) break; setupView.onKeyDown(wp); syncFocus(); redraw(); return 0;
        case WM_CHAR: if (!setupView.isEditing()) break; setupView.onChar(static_cast<wchar_t>(wp)); redraw(); return 0;
        case WM_KILLFOCUS: if (setupView.isEditing()) { setupView.leave(); redraw(); } break;
        case WM_MOUSEMOVE: move(x, y, (wp & MK_SHIFT) != 0); return 0;
        case WM_MOUSELEAVE: tracking = false; mx = my = -1; over = {}; if (!setupView.isDragging()) setupView.onMouseMove(-1, -1); redraw(); return 0;
        case WM_MOUSEWHEEL: {
            POINT q{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(wnd, &q);
            if (wheel(static_cast<float>(q.x) / s, static_cast<float>(q.y) / s, GET_WHEEL_DELTA_WPARAM(wp), (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0)) return 0;
            break; // the host may want to scroll
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && (over.part == Fretboard::Part::Pick || drag == Drag::Pick)) {
                SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32644 /* size left-right */)));
                return TRUE;
            }
            break;
        case WM_NCDESTROY: // by us, or together with the host's window
            KillTimer(wnd, kTimer);
            hwnd = nullptr;
            endDrag();
            setupView.leave();
            if (setupView.flush()) commitSetup(); // closed right after an edit
            SetWindowLongPtrW(wnd, GWLP_USERDATA, 0);
            break;
        default: break;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }
};

PluginGui::PluginGui(GuiLink& link) : d_(std::make_unique<Impl>(link)) {}
PluginGui::~PluginGui() = default;

void PluginGui::setScale(double scale) {
    scale = std::clamp(scale, kMinScale, kMaxScale);
    setSize(static_cast<uint32_t>(std::lround(kBaseW * scale)), static_cast<uint32_t>(std::lround(kBaseH * scale)));
}
void PluginGui::size(uint32_t& w, uint32_t& h) const { w = d_->pxW; h = d_->pxH; }
void PluginGui::adjustSize(uint32_t& w, uint32_t& h) {
    const double s = std::clamp(std::min(static_cast<double>(w) / kBaseW, static_cast<double>(h) / kBaseH), kMinScale, kMaxScale);
    w = static_cast<uint32_t>(std::lround(kBaseW * s));
    h = static_cast<uint32_t>(std::lround(kBaseH * s));
}
void PluginGui::setSize(uint32_t w, uint32_t h) {
    d_->pxW = std::max(1u, w);
    d_->pxH = std::max(1u, h);
    if (d_->hwnd) {
        SetWindowPos(d_->hwnd, nullptr, 0, 0, static_cast<int>(d_->pxW), static_cast<int>(d_->pxH), SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
        d_->redraw();
    }
}
bool PluginGui::setParent(void* hwnd) {
    HWND parent = static_cast<HWND>(hwnd);
    if (!IsWindow(parent)) return false;
    if (d_->hwnd) return SetParent(d_->hwnd, parent) != nullptr;
    d_->hwnd = CreateWindowExW(0, d_->className.c_str(), L"PhysicalGuitar", WS_CHILD | WS_CLIPSIBLINGS, 0, 0,
                               static_cast<int>(d_->pxW), static_cast<int>(d_->pxH), parent, nullptr, thisModule(), d_.get());
    if (!d_->hwnd) return false;
    SetTimer(d_->hwnd, kTimer, 33, nullptr);
    return true;
}
void PluginGui::show(bool on) { if (d_->hwnd) ShowWindow(d_->hwnd, on ? SW_SHOWNA : SW_HIDE); }

} // namespace pg::plugin
