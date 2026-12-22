// Loads PhysicalGuitar.vst3 the way a DAW does (VST3 SDK hosting classes) and compares its sound,
// sample by sample, with PhysicalGuitar.clap.

#include "plugin_script.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"

#include <memory>

using namespace Steinberg;
using namespace pgtest;

namespace {

struct Vst3Instance {
    std::unique_ptr<Vst::PlugProvider> prov;
    IPtr<Vst::IComponent> comp;
    IPtr<Vst::IEditController> ctl;
    FUnknownPtr<Vst::IAudioProcessor> proc{nullptr};

    explicit Vst3Instance(const VST3::Hosting::Module::Ptr& mod, const VST3::Hosting::ClassInfo& cls) {
        prov = std::make_unique<Vst::PlugProvider>(mod->getFactory(), cls, true);
        if (!prov->initialize()) return;
        comp = prov->getComponentPtr();
        ctl = prov->getControllerPtr();
        proc = FUnknownPtr<Vst::IAudioProcessor>(comp);
    }
    bool ok() const { return comp && ctl && proc; }

    // The wrapper keeps plain == normalized on the controller, so scale by the CLAP range like the
    // wrapper's processor does; hosts only ever deal in normalized values and display strings.
    static double normalized(ClapRef& clap, int id, double plain) {
        clap_param_info_t info{};
        const clap_plugin_t* p = clap.create();
        ClapRef::ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS)->get_info(p, static_cast<uint32_t>(id), &info);
        p->destroy(p);
        return (plain - info.min_value) / (info.max_value - info.min_value);
    }

    Render render(ClapRef& clap, const Script& script) {
        Render r;
        r.l.resize(kBlocks * kBlock); r.r = r.l; r.di = r.l;
        Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, static_cast<int32>(kBlock), kRate};
        proc->setupProcessing(setup);
        comp->activateBus(Vst::kEvent, Vst::kInput, 0, true);
        comp->activateBus(Vst::kAudio, Vst::kOutput, 0, true);
        comp->activateBus(Vst::kAudio, Vst::kOutput, 1, true);
        comp->setActive(true);
        proc->setProcessing(true);
        FUnknownPtr<Vst::IMidiMapping> midi(ctl);
        for (int b = 0; b < kBlocks; ++b) {
            Vst::ParameterChanges changes(16);
            Vst::EventList events(16);
            auto addParam = [&](Vst::ParamID id, double norm, int32 t) {
                int32 qi = 0, pi = 0;
                changes.addParameterData(id, qi)->addPoint(t, norm, pi);
            };
            for (const Ev& e : script) {
                if (e.block != b) continue;
                const int32 t = static_cast<int32>(e.time);
                if (e.kind == Ev::Param) {
                    addParam(static_cast<Vst::ParamID>(e.a), normalized(clap, e.a, e.b), t);
                } else if (e.kind == Ev::Midi) { // hosts send controllers through the mapped parameters
                    const bool wheel = (e.a & 0xF0) == 0xE0;
                    Vst::ParamID id = 0;
                    const int16 cc = wheel ? static_cast<int16>(Vst::kPitchBend) : static_cast<int16>(e.b);
                    if (midi && midi->getMidiControllerAssignment(0, 0, cc, id) == kResultTrue)
                        addParam(id, wheel ? ((e.c << 7) | static_cast<int>(e.b)) / 16383.0 : e.c / 127.0, t);
                } else {
                    Vst::Event ev{};
                    ev.sampleOffset = t;
                    if (e.kind == Ev::NoteOn) {
                        ev.type = Vst::Event::kNoteOnEvent;
                        ev.noteOn.pitch = static_cast<int16>(e.a);
                        ev.noteOn.velocity = static_cast<float>(e.b);
                        ev.noteOn.noteId = e.a;
                    } else {
                        ev.type = Vst::Event::kNoteOffEvent;
                        ev.noteOff.pitch = static_cast<int16>(e.a);
                        ev.noteOff.noteId = e.a;
                    }
                    events.addEvent(ev);
                }
            }
            float* main[2] = {&r.l[b * kBlock], &r.r[b * kBlock]};
            float* di[1] = {&r.di[b * kBlock]};
            Vst::AudioBusBuffers outs[2];
            outs[0].numChannels = 2; outs[0].channelBuffers32 = main;
            outs[1].numChannels = 1; outs[1].channelBuffers32 = di;
            Vst::ProcessData data;
            data.processMode = Vst::kRealtime;
            data.symbolicSampleSize = Vst::kSample32;
            data.numSamples = static_cast<int32>(kBlock);
            data.numOutputs = 2;
            data.outputs = outs;
            data.inputParameterChanges = &changes;
            data.inputEvents = &events;
            proc->process(data);
        }
        proc->setProcessing(false);
        comp->setActive(false);
        return r;
    }
};

} // namespace

int main() {
    std::cout << "=== VST3 Plugin Host Verification (PhysicalGuitar.vst3) ===\n";
    const std::string dir = exeDir();
    std::string err;
    auto mod = VST3::Hosting::Module::create(dir + "\\PhysicalGuitar.vst3", err);
    if (!mod) {
        std::cerr << "[FAIL] Could not load PhysicalGuitar.vst3: " << err << "\n";
        return 1;
    }
    ClapRef clap(dir + "\\PhysicalGuitar.clap");
    if (!clap.ok()) {
        std::cerr << "[FAIL] Could not load PhysicalGuitar.clap\n";
        return 1;
    }
    Vst::HostApplication hostApp;
    Vst::PluginContextFactory::instance().setPluginContext(&hostApp);

    bool ok = true;
    {
        VST3::Hosting::ClassInfo cls;
        int n = 0;
        for (auto& c : mod->getFactory().classInfos())
            if (c.category() == kVstAudioEffectClass) { cls = c; ++n; }
        ok &= check("One instrument class with the CLAP's name and version",
                    n == 1 && cls.name() == clap.desc()->name && cls.version() == clap.desc()->version &&
                        cls.subCategoriesString().find("Instrument") != std::string::npos,
                    cls.name() + " " + cls.version() + " [" + cls.subCategoriesString() + "]");
        ok &= check("The class id is the published one (projects refer to it)", cls.ID().toString() == "879107A0598B536A83C1605826DAC3D2", cls.ID().toString());

        Vst3Instance a(mod, cls);
        if (!check("Component, controller and processor are available", a.ok())) return 1;
        ok &= check("Outputs: stereo main + mono Line Out (DI); one event input",
                    a.comp->getBusCount(Vst::kAudio, Vst::kOutput) == 2 && a.comp->getBusCount(Vst::kEvent, Vst::kInput) == 1);

        const clap_plugin_t* ref = clap.create();
        const auto* params = ClapRef::ext<clap_plugin_params_t>(ref, CLAP_EXT_PARAMS);
        bool same = true;
        for (uint32_t i = 0; i < params->count(ref); ++i) {
            clap_param_info_t info{};
            params->get_info(ref, i, &info);
            Vst::ParameterInfo vi{};
            same &= a.ctl->getParameterInfo(static_cast<int32>(i), vi) == kResultOk && vi.id == i &&
                    vi.stepCount == ((info.flags & CLAP_PARAM_IS_STEPPED) ? static_cast<int32>(info.max_value - info.min_value) : 0) &&
                    std::abs(a.ctl->getParamNormalized(i) - vi.defaultNormalizedValue) < 1e-6;
            for (double plain : {info.min_value, info.default_value, info.max_value}) {
                char want[256] = "";
                params->value_to_text(ref, i, plain, want, sizeof(want));
                Vst::String128 got{};
                a.ctl->getParamStringByValue(i, (plain - info.min_value) / (info.max_value - info.min_value), got);
                same &= VST3::StringConvert::convert(got) == want;
            }
        }
        ok &= check("Every CLAP parameter is there with its id, steps, default and display text", same, std::to_string(params->count(ref)) + " parameters");
        ref->destroy(ref);

        FUnknownPtr<Vst::INoteExpressionController> nex(a.ctl);
        ok &= check("Note expressions: tuning and vibrato", nex && nex->getNoteExpressionCount(0, 0) == 2);

        for (const Guitar& g : kGuitars) {
            const Script s = paramScript(g.instrument, g.amp) + phraseScript(g.root);
            Vst3Instance inst(mod, cls);
            const Render v = inst.render(clap, s), c = clap.render(s, false);
            const double d = maxDiff(v, c);
            ok &= check(std::string(g.label) + ": same samples as the CLAP (main and DI)", d < 1e-6 && v.peak() > 0.005f && v.diPeak() > 0.0f,
                        "max difference " + std::to_string(d) + ", peak " + std::to_string(v.peak()));
        }
        {   // state: save in one instance, load in a fresh one, play
            const Script before = paramScript(7, 1);
            const Script phrase = phraseScript(40);
            Vst3Instance src(mod, cls), dst(mod, cls);
            src.render(clap, before);
            MemoryStream st;
            const bool saved = src.comp->getState(&st) == kResultOk;
            st.seek(0, IBStream::kIBSeekSet, nullptr);
            const bool loaded = dst.comp->setState(&st) == kResultOk;
            const double inst = dst.ctl->getParamNormalized(0) * 9.0;
            const Render v = dst.render(clap, phrase), c = clap.render(phrase, false, &before);
            const double d = maxDiff(v, c);
            ok &= check("State: a saved project restores the guitar and sounds the same", saved && loaded && std::lround(inst) == 7 && d < 1e-6 && v.peak() > 0.005f,
                        "instrument " + std::to_string(inst) + ", max difference " + std::to_string(d));
        }
        {   // the plugin's own window, opened the way a VST3 host does it
            Vst3Instance inst(mod, cls);
            IPtr<IPlugView> view = owned(inst.ctl->createView(Vst::ViewType::kEditor));
            ViewRect r{};
            HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 1200, 700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            const bool sized = view && view->isPlatformTypeSupported(kPlatformTypeHWND) == kResultTrue && view->getSize(&r) == kResultTrue && r.getWidth() > 0;
            bool opened = sized;
            for (int k = 0; k < 2 && opened; ++k) { // closed and opened again
                opened = view->attached(parent, kPlatformTypeHWND) == kResultTrue && GetWindow(parent, GW_CHILD) != nullptr;
                opened &= view->removed() == kResultTrue;
            }
            ok &= check("The plugin's window opens, closes and opens again", opened, std::to_string(r.getWidth()) + " x " + std::to_string(r.getHeight()));
            view = nullptr;
            DestroyWindow(parent);
        }
    }
    mod.reset();
    std::cout << (ok ? "ALL VST3 HOST CHECKS PASSED\n" : "SOME VST3 HOST CHECKS FAILED\n");
    return ok ? 0 : 1;
}
