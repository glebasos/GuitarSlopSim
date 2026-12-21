// Automated verification for TabPlayer looping, progressive speed trainer, and clock generation.

#include "core/guitar_engine.h"
#include "tab/tab_compiler.h"
#include "tab/tab_model.h"
#include "tab/tab_player.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

int gFailures = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    } else {
        std::printf("  OK: %s\n", msg);
    }
}

pg::tab::Song makeTestSong() {
    using namespace pg::tab;
    Song s;
    s.title = "Loop Trainer Test";
    s.tempo = 120.0; // 0.5s per quarter, 2.0s per 4/4 bar
    Track tr;
    tr.name = "Guitar";
    tr.tuning = {64, 59, 55, 50, 45, 40};

    for (int m = 0; m < 6; ++m) {
        MasterBar mb;
        mb.num = 4;
        mb.den = 4;
        s.masterBars.push_back(mb);

        Bar bar;
        std::vector<Beat> v;
        for (int b = 0; b < 4; ++b) {
            Beat bt;
            bt.startTick = b * kTicksPerQuarter;
            bt.durationTicks = kTicksPerQuarter;
            Note n;
            n.string = 1; // high E
            n.fret = m + 1; // distinct fret per bar (bar 0 -> fret 1, bar 2 -> fret 3, etc.)
            n.velocity = 95;
            bt.notes.push_back(n);
            v.push_back(std::move(bt));
        }
        bar.voices.push_back(std::move(v));
        tr.bars.push_back(std::move(bar));
    }
    s.tracks.push_back(std::move(tr));
    return s;
}

void stepSamples(pg::tab::TabPlayer& player, pg::GuitarEngine& engine, int count) {
    for (int i = 0; i < count; ++i) {
        player.tick(engine);
        double l = 0.0, r = 0.0;
        engine.stepHostSample(l, r);
    }
}

} // namespace

int main() {
    using namespace pg::tab;
    constexpr double kSR = 48000.0;

    Song song = makeTestSong();
    CompiledTab tab = TabCompiler::compile(song, 0);
    expect(tab.bars.size() == 6, "compiled 6 test bars");
    expect(std::abs(tab.bars[2].t0 - 4.0) < 1e-6 && std::abs(tab.bars[3].t1 - 8.0) < 1e-6,
           "bars 2..3 span [4.0s, 8.0s]");

    pg::GuitarEngine engine;
    engine.init(pg::InstrumentType::ElectricStrat, kSR, pg::StringSolverType::ModalSav);
    TabPlayer player;
    player.init(kSR);
    player.setTab(engine, &tab);

    // 1. Fixed-speed bar-range loop [bar 2 .. bar 3] = [4.0s, 8.0s]
    {
        LoopSettings cfg;
        cfg.enabled = true;
        cfg.startSec = tab.bars[2].t0; // 4.0s (fret 3)
        cfg.endSec = tab.bars[3].t1;   // 8.0s (fret 4)
        cfg.progressive = false;
        player.setLoop(engine, cfg, true);
        player.setSpeed(1.0);
        player.play();

        const uint32_t gen0 = player.clockGen();
        // Run 4.05 seconds (just past 1 full loop wrap)
        stepSamples(player, engine, static_cast<int>(kSR * 4.05));
        expect(player.playing(), "loop stays playing after wrap");
        expect(player.loopTotalPasses() == 1, "completed exactly 1 loop pass");
        expect(player.clockGen() == gen0 + 1, "clockGen incremented on loop wrap");
        expect(player.time() >= 4.0 && player.time() < 4.15, "time wrapped cleanly back into bar 2");
        expect(player.stringFret(5) == 3, "bar 2 downbeat fret (3) re-triggered after wrap");
    }

    // 2. Progressive Speed Trainer: 70% -> 100% (+10% 1x)
    {
        LoopSettings cfg;
        cfg.enabled = true;
        cfg.startSec = tab.bars[2].t0; // 4.0s
        cfg.endSec = tab.bars[2].t1;   // 6.0s (2.0s loop)
        cfg.progressive = true;
        cfg.startSpeed = 0.70;
        cfg.endSpeed = 1.00;
        cfg.stepSpeed = 0.10;
        cfg.repeatsPerStep = 1;
        player.setLoop(engine, cfg, true);
        player.play();

        expect(std::abs(player.speed() - 0.70) < 1e-6, "trainer starts at 70%");

        // Pass 1 at 70%: takes 2.0 / 0.70 = 2.857s -> run 2.90s
        stepSamples(player, engine, static_cast<int>(kSR * 2.90));
        expect(player.loopTotalPasses() == 1, "pass 1 completed");
        expect(std::abs(player.speed() - 0.80) < 1e-6, "speed stepped to 80% after pass 1");

        // Pass 2 at 80%: takes 2.0 / 0.80 = 2.50s -> run 2.55s
        stepSamples(player, engine, static_cast<int>(kSR * 2.55));
        expect(player.loopTotalPasses() == 2, "pass 2 completed");
        expect(std::abs(player.speed() - 0.90) < 1e-6, "speed stepped to 90% after pass 2");

        // Pass 3 at 90%: takes 2.0 / 0.90 = 2.222s -> run 2.25s
        stepSamples(player, engine, static_cast<int>(kSR * 2.25));
        expect(player.loopTotalPasses() == 3, "pass 3 completed");
        expect(std::abs(player.speed() - 1.00) < 1e-6, "speed reached target 100% after pass 3");

        // Pass 4 at 100%: should clamp at 100%
        stepSamples(player, engine, static_cast<int>(kSR * 2.05));
        expect(player.loopTotalPasses() == 4, "pass 4 completed");
        expect(std::abs(player.speed() - 1.00) < 1e-6, "speed stays clamped at target 100%");

        // Stop resets trainer back to startSpeed and rewinds to loopStart
        player.stop(engine);
        expect(!player.playing(), "stop halts playback");
        expect(std::abs(player.speed() - 0.70) < 1e-6, "stop resets trainer speed to 70%");
        expect(std::abs(player.time() - 4.0) < 1e-6, "stop rewinds to loop start");
    }

    // 3. Progressive Speed Trainer with 2x repeats per step: 60% -> 80% (+10% 2x)
    {
        LoopSettings cfg;
        cfg.enabled = true;
        cfg.startSec = tab.bars[0].t0; // 0.0s
        cfg.endSec = tab.bars[0].t1;   // 2.0s
        cfg.progressive = true;
        cfg.startSpeed = 0.60;
        cfg.endSpeed = 0.80;
        cfg.stepSpeed = 0.10;
        cfg.repeatsPerStep = 2;
        player.setLoop(engine, cfg, true);
        player.play();

        expect(std::abs(player.speed() - 0.60) < 1e-6, "2x trainer starts at 60%");
        // 1st pass at 60%: 2.0 / 0.60 = 3.333s
        stepSamples(player, engine, static_cast<int>(kSR * 3.36));
        expect(player.loopTotalPasses() == 1 && player.loopPass() == 1, "pass 1/2 at 60%");
        expect(std::abs(player.speed() - 0.60) < 1e-6, "speed remains 60% after 1st pass of 2x");

        // 2nd pass at 60%
        stepSamples(player, engine, static_cast<int>(kSR * 3.36));
        expect(player.loopTotalPasses() == 2 && player.loopPass() == 0, "pass 2/2 completed -> stepped");
        expect(std::abs(player.speed() - 0.70) < 1e-6, "speed stepped to 70% after 2 passes");
    }

    // 4. Legato scheduling: the destination of a hammer-on / pull-off / legato slide, plain or
    //    from a GP3-5 grace note, must not be picked again
    {
        auto legatoSong = [](bool grace, GraceTransition gt, int fromFret, int toFret) {
            Song s;
            s.tempo = 120.0;
            Track tr;
            tr.name = "Guitar";
            tr.tuning = {64, 59, 55, 50, 45, 40};
            s.masterBars.push_back(MasterBar{});
            Bar bar;
            std::vector<Beat> v;
            auto beat = [&](int start, int dur, int fret, bool hammer) {
                Beat b;
                b.startTick = start;
                b.durationTicks = dur;
                Note n;
                n.string = 3; // G
                n.fret = fret;
                n.hammer = hammer;
                b.notes.push_back(n);
                v.push_back(b);
                return &v.back().notes.back();
            };
            if (grace) {
                Note* n = beat(kTicksPerQuarter, kTicksPerQuarter, toFret, false);
                n->graceFret = fromFret;
                n->graceTicks = 120;
                n->graceTransition = gt;
            } else {
                beat(0, kTicksPerQuarter / 2, fromFret, true);
                beat(kTicksPerQuarter / 2, kTicksPerQuarter / 2, toFret, false);
            }
            bar.voices.push_back(std::move(v));
            tr.bars.push_back(std::move(bar));
            s.tracks.push_back(std::move(tr));
            return s;
        };
        // picks and legato moves on the G string (engine course 3) from 1 ms before `t` on
        auto count = [](const CompiledTab& c, double t, Op op) {
            int k = 0;
            for (const auto& a : c.actions) if (a.s == 3 && a.op == op && a.t >= t - 0.001) ++k;
            return k;
        };
        const double t8 = 0.25, tMain = 0.5;
        const CompiledTab h = TabCompiler::compile(legatoSong(false, GraceTransition::None, 5, 7), 0);
        expect(count(h, t8, Op::Pluck) == 0 && count(h, t8, Op::Hammer) == 1, "5h7: hammered, not picked");
        const CompiledTab p = TabCompiler::compile(legatoSong(false, GraceTransition::None, 7, 5), 0);
        expect(count(p, t8, Op::Pluck) == 0 && count(p, t8, Op::Hammer) == 1, "7p5: pulled off, not picked");
        const CompiledTab gh = TabCompiler::compile(legatoSong(true, GraceTransition::Hammer, 5, 7), 0);
        expect(count(gh, tMain, Op::Pluck) == 0 && count(gh, tMain, Op::Hammer) == 1, "grace 5 -hammer-> 7: main note not picked");
        const CompiledTab gs = TabCompiler::compile(legatoSong(true, GraceTransition::Slide, 5, 7), 0);
        expect(count(gs, tMain, Op::Pluck) == 0 && count(gs, tMain - 0.05, Op::SlideTo) == 1, "grace 5 -slide-> 7: main note slid into, not picked");
        const CompiledTab gn = TabCompiler::compile(legatoSong(true, GraceTransition::None, 5, 7), 0);
        expect(count(gn, tMain, Op::Pluck) == 1, "grace without transition: main note picked");
    }

    if (gFailures > 0) {
        std::fprintf(stderr, "\n%d test(s) failed.\n", gFailures);
        return 1;
    }
    std::printf("\nAll TabPlayer loop & progressive speed tests passed!\n");
    return 0;
}
