// Opens the window of PhysicalGuitar.clap the way a host does (embedded in a parent window), works
// its controls with mouse messages and checks what the host hears of it.
//   test_plugin_gui                  the checks (the window stays hidden)
//   test_plugin_gui --shots <dir>    also paints every page and guitar to PNG files, without sound

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objidl.h>
#include <algorithm>
namespace Gdiplus { using std::max; using std::min; }
#include <gdiplus.h>

#include "plugin/clap_abi.h"
#include "plugin_script.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")

using pgtest::check;

namespace {

struct Host {
    clap_host_t host{};
    int flushRequests = 0, rescans = 0, dirty = 0;
    static Host* of(const clap_host_t* h) { return static_cast<Host*>(h->host_data); }
    static void CLAP_ABI rescan(const clap_host_t* h, uint32_t) { ++of(h)->rescans; }
    static void CLAP_ABI clear(const clap_host_t*, clap_id, uint32_t) {}
    static void CLAP_ABI requestFlush(const clap_host_t* h) { ++of(h)->flushRequests; }
    static void CLAP_ABI markDirty(const clap_host_t* h) { ++of(h)->dirty; }
    static const void* CLAP_ABI ext(const clap_host_t*, const char* id) {
        static const clap_host_params_t params = {rescan, clear, requestFlush};
        static const clap_host_state_t state = {markDirty};
        if (std::string(id) == CLAP_EXT_PARAMS) return &params;
        if (std::string(id) == CLAP_EXT_STATE) return &state;
        return nullptr;
    }
    static void CLAP_ABI nop(const clap_host_t*) {}
    Host() {
        host.clap_version = CLAP_VERSION_INIT;
        host.host_data = this;
        host.name = "PhysicalGuitarGuiTest";
        host.vendor = host.url = host.version = "";
        host.get_extension = ext;
        host.request_restart = host.request_process = host.request_callback = nop;
    }
};

struct Out { int type; clap_id id; double v; };
std::vector<Out> gOut;
bool CLAP_ABI pushOut(const clap_output_events_t*, const clap_event_header_t* e) {
    if (e->type == CLAP_EVENT_PARAM_VALUE) {
        const auto* p = reinterpret_cast<const clap_event_param_value_t*>(e);
        gOut.push_back({e->type, p->param_id, p->value});
    } else if (e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || e->type == CLAP_EVENT_PARAM_GESTURE_END) {
        gOut.push_back({e->type, reinterpret_cast<const clap_event_param_gesture_t*>(e)->param_id, 0.0});
    }
    return true;
}
uint32_t CLAP_ABI noEvents(const clap_input_events_t*) { return 0; }
const clap_event_header_t* CLAP_ABI noEvent(const clap_input_events_t*, uint32_t) { return nullptr; }
const clap_input_events_t kNoIn{nullptr, noEvents, noEvent};
const clap_output_events_t kOut{nullptr, pushOut};

struct Plugin {
    const clap_plugin_t* p = nullptr;
    const clap_plugin_gui_t* gui = nullptr;
    const clap_plugin_params_t* params = nullptr;
    template <class T> const T* ext(const char* id) const { return static_cast<const T*>(p->get_extension(p, id)); }
    double value(clap_id id) const { double v = -1e9; params->get_value(p, id, &v); return v; }
    std::string state() const { // as saved in a project: the build in it is readable text
        std::string s;
        const clap_ostream_t out{&s, [](const clap_ostream_t* o, const void* d, uint64_t n) -> int64_t {
            static_cast<std::string*>(o->ctx)->append(static_cast<const char*>(d), static_cast<size_t>(n));
            return static_cast<int64_t>(n);
        }};
        ext<clap_plugin_state_t>(CLAP_EXT_STATE)->save(p, &out);
        return s;
    }
    bool load(const std::string& s) const {
        struct In { const std::string* s; size_t at; } from{&s, 0};
        const clap_istream_t in{&from, [](const clap_istream_t* i, void* d, uint64_t n) -> int64_t {
            In& f = *static_cast<In*>(i->ctx);
            const size_t k = std::min(static_cast<size_t>(n), f.s->size() - f.at);
            std::copy_n(f.s->data() + f.at, k, static_cast<char*>(d));
            f.at += k;
            return static_cast<int64_t>(k);
        }};
        return ext<clap_plugin_state_t>(CLAP_EXT_STATE)->load(p, &in);
    }
    float process(int blocks) { // returns the peak
        float l[256], r[256], *ch[2] = {l, r}, peak = 0.0f;
        for (int b = 0; b < blocks; ++b) {
            clap_audio_buffer_t out{};
            out.data32 = ch;
            out.channel_count = 2;
            clap_process_t pr{};
            pr.frames_count = 256;
            pr.audio_outputs = &out;
            pr.audio_outputs_count = 1;
            pr.in_events = &kNoIn;
            pr.out_events = &kOut;
            p->process(p, &pr);
            for (float s : l) peak = std::max(peak, std::abs(s));
        }
        return peak;
    }
};

HWND child(HWND parent) { return GetWindow(parent, GW_CHILD); }
LPARAM at(int x, int y) { return MAKELPARAM(x, y); }
void click(HWND w, int x, int y) {
    SendMessageW(w, WM_MOUSEMOVE, 0, at(x, y));
    SendMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, at(x, y));
    SendMessageW(w, WM_LBUTTONUP, 0, at(x, y));
}
void drag(HWND w, int x0, int y0, int x1, int y1) {
    SendMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, at(x0, y0));
    for (int k = 1; k <= 8; ++k) SendMessageW(w, WM_MOUSEMOVE, MK_LBUTTON, at(x0 + (x1 - x0) * k / 8, y0 + (y1 - y0) * k / 8));
    SendMessageW(w, WM_LBUTTONUP, 0, at(x1, y1));
}
void wheel(HWND w, int x, int y, int notches) {
    POINT q{x, y};
    ClientToScreen(w, &q);
    for (int k = 0; k < std::abs(notches); ++k) SendMessageW(w, WM_MOUSEWHEEL, MAKEWPARAM(0, notches > 0 ? WHEEL_DELTA : -WHEEL_DELTA), at(q.x, q.y));
}
// Click a value, type another one, Enter
void type(HWND w, int x, int y, const char* text) {
    click(w, x, y);
    for (const char* c = text; *c; ++c) SendMessageW(w, WM_CHAR, static_cast<WPARAM>(*c), 0);
    SendMessageW(w, WM_KEYDOWN, VK_RETURN, 0);
}
// The five pages, left to right
enum Tab { Playing, Guitar, Strings, Build, Output };
// Paints the window into a bitmap: returns how many different colours it has, optionally saves it
int shot(HWND w, const std::string& file = {}, std::vector<COLORREF>* pixels = nullptr) {
    RECT r;
    GetClientRect(w, &r);
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, r.right, r.bottom);
    HGDIOBJ old = SelectObject(dc, bmp);
    SendMessageW(w, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    std::vector<COLORREF> px;
    for (int y = 3; y < r.bottom; y += 9) for (int x = 3; x < r.right; x += 9) px.push_back(GetPixel(dc, x, y));
    if (pixels) *pixels = px;
    std::sort(px.begin(), px.end());
    const int colours = static_cast<int>(std::unique(px.begin(), px.end()) - px.begin());
    SelectObject(dc, old);
    if (!file.empty()) {
        Gdiplus::Bitmap b(bmp, nullptr);
        CLSID png;
        CLSIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &png);
        b.Save(std::wstring(file.begin(), file.end()).c_str(), &png);
        std::cout << "  wrote " << file << "\n";
    }
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return colours;
}

void openTab(HWND w, int tab) {
    click(w, 58 + 84 * tab, 71);
    shot(w); // a hidden window is not painted, and the setup pages find their values by the last picture
}

} // namespace

int main(int argc, char** argv) {
    std::cout << "=== Plugin window (PhysicalGuitar.clap) ===\n";
    std::string shots;
    for (int k = 1; k + 1 < argc; ++k) if (std::string(argv[k]) == "--shots") shots = argv[k + 1];
    const std::string dir = pgtest::exeDir(), file = dir + "\\PhysicalGuitar.clap";
    HMODULE mod = LoadLibraryA(file.c_str());
    const auto* entry = mod ? reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(mod, "clap_entry")) : nullptr;
    if (!entry || !entry->init(file.c_str())) { std::cerr << "[FAIL] Could not load PhysicalGuitar.clap\n"; return 1; }
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    ULONG_PTR gdip = 0;
    Gdiplus::GdiplusStartupInput gin;
    Gdiplus::GdiplusStartup(&gdip, &gin, nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"pg_gui_test_host";
    RegisterClassW(&wc);
    auto newParent = [&] { return CreateWindowW(L"pg_gui_test_host", L"", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 1200, 760, nullptr, nullptr, wc.hInstance, nullptr); };

    Host host;
    Plugin a;
    a.p = factory->create_plugin(factory, &host.host, factory->get_plugin_descriptor(factory, 0)->id);
    a.p->init(a.p);
    a.gui = a.ext<clap_plugin_gui_t>(CLAP_EXT_GUI);
    a.params = a.ext<clap_plugin_params_t>(CLAP_EXT_PARAMS);
    bool ok = check("The plugin offers a window", a.gui != nullptr);
    if (!ok) return 1;
    a.p->activate(a.p, 48000.0, 32, 256);
    a.p->start_processing(a.p);

    ok &= check("Embedded win32 only", a.gui->is_api_supported(a.p, "win32", false) && !a.gui->is_api_supported(a.p, "win32", true) && !a.gui->is_api_supported(a.p, "cocoa", false));
    HWND parent = newParent();
    clap_window_t win{};
    win.api = CLAP_WINDOW_API_WIN32;
    win.win32 = parent;
    uint32_t w = 0, h = 0;
    const bool opened = a.gui->create(a.p, "win32", false) && a.gui->get_size(a.p, &w, &h) && a.gui->set_parent(a.p, &win) && a.gui->show(a.p);
    ok &= check("create, get_size, set_parent, show", opened,
                std::to_string(w) + " x " + std::to_string(h));
    HWND v = child(parent);
    ok &= check("The window paints", v && shot(v) > 100);

    // sizes: proportions are kept, the scale of a high-DPI screen is applied
    {
        uint32_t aw = 1500, ah = 700, sw = 0, sh = 0;
        a.gui->adjust_size(a.p, &aw, &ah);
        const bool ratio = std::abs(static_cast<double>(aw) / ah - static_cast<double>(w) / h) < 0.01 && ah <= 700;
        a.gui->set_scale(a.p, 1.5);
        a.gui->get_size(a.p, &sw, &sh);
        RECT r;
        GetClientRect(v, &r);
        ok &= check("Resizing keeps the proportions; 150 % scale gives a window 1.5 times as large",
                    ratio && sw == w * 3 / 2 && r.right == static_cast<LONG>(sw) && r.bottom == static_cast<LONG>(sh) && shot(v, shots.empty() ? "" : shots + "\\scale150.png") > 100);
        a.gui->set_scale(a.p, 1.0);
    }

    // a knob: begin, values, end; the parameter follows at once
    {
        a.process(1);
        gOut.clear();
        const double before = a.value(39);
        drag(v, 64, 458, 64, 396); // Touch
        const double after = a.value(39);
        const int asked = host.flushRequests;
        a.process(1);
        const bool order = gOut.size() >= 3 && gOut.front().type == CLAP_EVENT_PARAM_GESTURE_BEGIN && gOut.back().type == CLAP_EVENT_PARAM_GESTURE_END &&
                           std::all_of(gOut.begin(), gOut.end(), [](const Out& o) { return o.id == 39; }) && gOut[gOut.size() - 2].v == after;
        ok &= check("Dragging a knob moves its parameter and tells the host (begin, values, end)", after > before + 0.1 && order && asked > 0,
                    std::to_string(before) + " -> " + std::to_string(after) + ", " + std::to_string(gOut.size()) + " events");
        SendMessageW(v, WM_LBUTTONDBLCLK, MK_LBUTTON, at(64, 458));
        SendMessageW(v, WM_LBUTTONUP, 0, at(64, 458));
        ok &= check("A double click puts it back", std::abs(a.value(39) - 0.5) < 1e-9);
        gOut.clear();
        a.params->flush(a.p, &kNoIn, &kOut); // a host that is not processing
        ok &= check("Edits also reach a host that only flushes", gOut.size() == 3);
    }

    // choices and the guitar menu's arrows
    {
        click(v, 500, 411); // Technique: Legato
        ok &= check("A technique can be chosen", a.value(8) == 1.0, "Play Mode = " + std::to_string(a.value(8)));
        click(v, 500, 384);
        click(v, 59, 24);   // next guitar
        ok &= check("The arrows step through the guitars", a.value(0) == 1.0 && a.value(8) == 0.0);
    }

    // tooltips: not at once, up while the mouse rests on a control, gone after a click
    {
        a.process(400);
        SendMessageW(v, WM_TIMER, 1, 0);
        const auto rest = [&](int x, int y, DWORD ms, const char* name) {
            SendMessageW(v, WM_MOUSEMOVE, 0, at(x, y));
            SendMessageW(v, WM_TIMER, 1, 0);
            Sleep(ms);
            SendMessageW(v, WM_TIMER, 1, 0);
            std::vector<COLORREF> px;
            shot(v, shots.empty() ? "" : shots + "\\" + name, &px);
            return px;
        };
        const auto differ = [](const std::vector<COLORREF>& p, const std::vector<COLORREF>& q) {
            int n = 0;
            for (size_t k = 0; k < p.size(); ++k) n += p[k] != q[k];
            return n;
        };
        const auto before = rest(64, 458, 0, "tip_before.png");
        const auto after = rest(64, 458, 520, "tip_knob.png");
        const auto next = rest(500, 411, 0, "tip_option.png"); // straight on from a control with its box up
        click(v, 500, 384);
        SendMessageW(v, WM_MOUSEMOVE, 0, at(64, 458));
        SendMessageW(v, WM_LBUTTONDOWN, MK_LBUTTON, at(64, 458));
        SendMessageW(v, WM_LBUTTONUP, 0, at(64, 458));
        const auto clicked = rest(64, 458, 520, "tip_clicked.png");
        SendMessageW(v, WM_MOUSELEAVE, 0, 0);
        SendMessageW(v, WM_TIMER, 1, 0);
        const int up = differ(before, after), gone = differ(before, clicked);
        ok &= check("A tooltip comes up when the mouse rests on a knob, and a click puts it away", up > 80 && differ(before, next) > 80 && gone < up / 2,
                    std::to_string(up) + " and " + std::to_string(gone) + " of " + std::to_string(before.size()) + " points differ");
    }

    // the strings: a click on the neck sounds, the live picture arrives
    {
        a.process(200);
        SendMessageW(v, WM_LBUTTONDOWN, MK_LBUTTON, at(400, 258));
        const float peak = a.process(40);
        SendMessageW(v, WM_TIMER, 1, 0);
        const int ringing = shot(v, shots.empty() ? "" : shots + "\\ringing.png");
        SendMessageW(v, WM_LBUTTONUP, 0, at(400, 258));
        a.process(300);
        const float tail = a.process(40);
        ok &= check("A click on the neck plucks a string; letting go stops it", peak > 0.002f && ringing > 100 && tail < 0.2f * peak,
                    "peak " + std::to_string(peak) + ", after release " + std::to_string(tail));
    }

    // setup files through the preset extension: the window and the state know the name
    {
        const std::string js = dir + "\\test_gui_setup.json";
        FILE* f = nullptr;
        if (fopen_s(&f, js.c_str(), "wb") == 0 && f) {
            std::fputs("{ \"name\": \"Drop C test\", \"instrument\": { \"index\": 4, \"tuning\": [36, 43, 48, 53, 57, 62] } }", f);
            std::fclose(f);
        }
        const auto* pl = a.ext<clap_plugin_preset_load_t>(CLAP_EXT_PRESET_LOAD);
        const bool loaded = pl->from_location(a.p, CLAP_PRESET_DISCOVERY_LOCATION_FILE, js.c_str(), nullptr);
        a.process(4);
        SendMessageW(v, WM_TIMER, 1, 0);
        ok &= check("A setup file loads while the window is open", loaded && a.value(0) == 4.0 && shot(v, shots.empty() ? "" : shots + "\\drop_c.png") > 100);
    }

    // the Strings and Build pages: rows of 25 from y = 170, highest string on top; rows of 24 below them
    {
        const auto settle = [&] { Sleep(170); SendMessageW(v, WM_TIMER, 1, 0); a.process(2); };
        const auto has = [&](const char* text) { return a.state().find(text) != std::string::npos; };
        openTab(v, Strings);
        const int dirty = host.dirty;
        click(v, 240, 307);
        const bool typing = GetFocus() == v;
        SendMessageW(v, WM_KEYDOWN, VK_ESCAPE, 0);
        ok &= check("The window has the keyboard only while a value is typed", typing && GetFocus() != v);
        const std::string loaded = a.state();
        wheel(v, 160, 307, 2);              // lowest string: C2 -> D2
        type(v, 240, 307, "-20");           // and 20 cents flat
        type(v, 360, 182, "11");            // highest string: .011
        ok &= check("Strings page: nothing changes before the edit has settled", a.state() == loaded);
        settle();
        ok &= check("Strings page: note by wheel, detune and gauge typed; saved with the project, which the host hears of",
                    has("\"tuning\": [38, 43, 48, 53, 57, 62]") && has("\"detuneCents\": [-20, 0, 0, 0, 0, 0]") &&
                    has("\"gaugeInch\": [0, 0, 0, 0, 0, 0.011]") && host.dirty > dirty);
        ok &= check("The setup's name says that it was changed", has("\"name\": \"Drop C test (edited)\""));
        a.process(400);
        const float quiet = a.process(20);
        click(v, 1010, 115); // Strum
        const float loud = a.process(60);
        ok &= check("Strum plays the open strings", loud > 0.002f && loud > 5.0f * quiet, "peak " + std::to_string(loud) + " after " + std::to_string(quiet));

        openTab(v, Build);
        type(v, 312, 178, "700");           // Scale, bass side
        openTab(v, Strings);                // leaving the page applies it at once
        ok &= check("Build page: the scale can be typed", has("\"scaleLengthMm\": 700,"));
        const std::string edited = a.state();
        openTab(v, Build);
        SendMessageW(v, WM_RBUTTONDOWN, MK_RBUTTON, at(312, 178));
        drag(v, 312, 226, 342, 226);        // Action, bass side
        settle();
        ok &= check("A right click puts a value back, a sideways drag changes one", has("\"scaleLengthMm\": 0,") && !has("\"actionBassMm\": 0,"));
        const double frets = a.value(26);
        click(v, 312, 370);                 // Frets
        settle();
        ok &= check("Fretless is the same setting as the plugin's parameter", frets == 0.0 && a.value(26) == 1.0);
        ok &= check("An older state brings its own guitar back while the page is open", a.load(edited) && (a.process(4), SendMessageW(v, WM_TIMER, 1, 0), true) &&
                    a.state() == edited && a.value(26) == 0.0);

        click(v, 105, 115);                 // Reset all
        settle();
        ok &= check("Reset all: the instrument's own strings and build", has("\"tuning\": [0, 0, 0, 0, 0, 0]") && has("\"scaleLengthMm\": 0,") && !has("Drop C test"));
        openTab(v, Strings);
        wheel(v, 160, 307, -2);
        click(v, 59, 24);                   // next guitar, straight after an edit
        settle();
        ok &= check("Another guitar starts from its own strings", a.value(0) != 4.0 && has("\"tuning\": [0, 0, 0, 0"));
        click(v, 33, 24);
        openTab(v, Playing);
    }

    if (!shots.empty()) {
        const char* pages[5] = {"playing", "guitar", "strings", "build", "output"};
        auto set = [&](clap_id id, double x) {
            struct L { clap_event_param_value_t ev{}; } l;
            l.ev.header = {sizeof(l.ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            l.ev.param_id = id;
            l.ev.value = x;
            const clap_input_events_t in{&l, [](const clap_input_events_t*) -> uint32_t { return 1; },
                                         [](const clap_input_events_t* q, uint32_t) -> const clap_event_header_t* { return &static_cast<L*>(q->ctx)->ev.header; }};
            a.params->flush(a.p, &in, &kOut);
        };
        for (int g : {3, 2, 5, 8, 9}) {
            set(0, g);
            a.process(4);
            for (int k = 0; k < 5; ++k) {
                openTab(v, k);
                SendMessageW(v, WM_MOUSELEAVE, 0, 0);
                shot(v, shots + "\\g" + std::to_string(g) + "_" + pages[k] + ".png");
            }
        }
        set(0, 3); set(31, 1); a.process(4);
        shot(v, shots + "\\amp.png");
        openTab(v, Playing);
        for (int m : {5, 7, 12}) { set(8, m); a.process(2); shot(v, shots + "\\mode" + std::to_string(m) + ".png"); }
        a.gui->set_scale(a.p, 0.75);
        shot(v, shots + "\\scale75.png");
        a.gui->set_scale(a.p, 1.5);
        click(v, 226 * 3 / 2, 71 * 3 / 2);
        shot(v, shots + "\\strings150.png");
        click(v, 58 * 3 / 2, 71 * 3 / 2);
        a.gui->set_scale(a.p, 1.0);
    }

    // close and reopen; a parent that dies first; destroy without closing
    a.gui->destroy(a.p);
    ok &= check("Closing removes the window", child(parent) == nullptr);
    a.gui->create(a.p, "win32", false);
    a.gui->set_parent(a.p, &win);
    ok &= check("It opens again", child(parent) != nullptr && shot(child(parent)) > 100);
    DestroyWindow(parent);
    a.process(4);
    parent = newParent();
    win.win32 = parent;
    ok &= check("It survives the host destroying the parent first", a.gui->set_parent(a.p, &win) && child(parent) != nullptr);
    a.p->stop_processing(a.p);
    a.p->deactivate(a.p);
    a.p->destroy(a.p);
    ok &= check("Destroying the plugin closes an open window", child(parent) == nullptr);
    DestroyWindow(parent);

    { // a host without any extension (the LV2 wrapper is one)
        clap_host_t bare{};
        bare.clap_version = CLAP_VERSION_INIT;
        const clap_plugin_t* p = factory->create_plugin(factory, &bare, factory->get_plugin_descriptor(factory, 0)->id);
        parent = newParent();
        win.win32 = parent;
        const auto* gui = static_cast<const clap_plugin_gui_t*>(p->get_extension(p, CLAP_EXT_GUI));
        bool fine = p->init(p) && gui->create(p, "win32", false) && gui->set_parent(p, &win) && shot(child(parent)) > 100;
        drag(child(parent), 64, 458, 64, 396);
        p->destroy(p);
        DestroyWindow(parent);
        ok &= check("Works before activation and in a host without extensions", fine);
    }
    Gdiplus::GdiplusShutdown(gdip);
    entry->deinit();
    FreeLibrary(mod);
    std::cout << (ok ? "ALL PLUGIN WINDOW CHECKS PASSED\n" : "SOME PLUGIN WINDOW CHECKS FAILED\n");
    return ok ? 0 : 1;
}
