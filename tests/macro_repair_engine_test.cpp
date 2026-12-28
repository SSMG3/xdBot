#include "../src/repair/macro_repair.hpp"
#include "../src/repair/report_pages.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <limits>
#include <random>
#include <unordered_set>

using namespace macro_repair;

struct Pt { float x = 0, y = 0; };
struct FD { Pt pos; float rotation = 0; double xVelocity = 0, yVelocity = 0; };
struct FF { int frame = 0; FD p1; FD p2; };
struct In {
    uint64_t frame = 0;
    uint8_t button = 0;
    bool player2 = false;
    bool down = false;
    In() = default;
    In(uint64_t f, uint8_t b, bool p2, bool d) : frame(f), button(b), player2(p2), down(d) {}
};

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                  \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static FF fix(int frame, float x = 1, float y = 2) {
    FF f;
    f.frame = frame;
    f.p1.pos = {x, y};
    f.p2.pos = {x, y};
    return f;
}

static bool sorted(std::vector<In> const& v) {
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i].frame < v[i - 1].frame) return false;
    return true;
}

static void testReportPages() {
    auto empty = reportPages("");
    CHECK(empty.size() == 1 && empty[0].empty());
    auto pages = reportPages("<cy>" + std::string(400, 'x') + "</c>");
    CHECK(pages.size() > 1);
    for (auto const& page : pages) {
        CHECK(page.find("<cy>") != std::string::npos);
        CHECK(page.find("</c>") != std::string::npos);
        CHECK(page.find(std::string(37, 'x')) == std::string::npos);
    }
    auto unicode = reportPages(std::string(36, 'a') + "é");
    CHECK(unicode.size() == 1 && unicode[0].find("\n") != std::string::npos);
    CHECK(unicode[0].find("é") != std::string::npos);
}

static void testVersions() {
    CHECK(describeVersion("xdBot", 2500).era == Era::Legacy);
    CHECK(describeVersion("xdBot", 2500).text == "2.5.0");
    CHECK(describeVersion("xdBot", 2311).text == "2.3.11");
    CHECK(describeVersion("xdBot", 2600).era == Era::Current);
    CHECK(describeVersion("xdBot", 2601).era == Era::Current);
    CHECK(describeVersion("xdBot", 0).era == Era::Other);
    CHECK(describeVersion("Pathfinder", 2500).era == Era::Other);
    CHECK(describeVersion("xdBot", 2400).era == Era::Legacy);
    CHECK(formatVersion(2601) == "2.6.1");
    CHECK(formatVersion(0) == "unknown");
}

static void testCleanMacroUntouched() {
    std::vector<In> in = {{10, 1, false, true}, {20, 1, false, false}, {30, 2, true, true}, {40, 2, true, false}};
    std::vector<FF> fx = {fix(5), fix(10), fix(15)};
    double fr = 240;
    auto before = in;
    auto r = repair(in, fx, fr);
    CHECK(r.clean());
    CHECK(in.size() == before.size());
    for (size_t i = 0; i < in.size(); ++i) CHECK(in[i].frame == before[i].frame && in[i].down == before[i].down);
    CHECK(fx.size() == 3);
    CHECK(r.heldAtEnd == 0);
}

static void testInputRepairs() {
    std::vector<In> in = {
        {50, 1, false, false},
        {30, 1, false, true},
        {10, 1, false, true},
        {10, 1, false, true},
        {20, 1, false, false},
        {20, 9, false, true},
        {20, 0, false, false},
        {60, 2, false, true},
        {70, 2, false, true},
        {80, 3, false, false},
    };
    std::vector<FF> fx;
    double fr = 240;
    auto r = repair(in, fx, fr);
    CHECK(r.outOfOrderInputs > 0);
    CHECK(r.invalidButtons == 2);
    CHECK(r.duplicateInputs == 1);
    CHECK(r.orphanReleases == 1);
    CHECK(r.redundantPresses == 1);
    CHECK(r.heldAtEnd == 1);
    CHECK(sorted(in));
    CHECK(in.size() == 6);
    CHECK(in[0].frame == 10 && in[0].down);
    CHECK(in[1].frame == 20 && !in[1].down);
    CHECK(in[2].frame == 30 && in[2].down);
    auto again = analyze(in, fx, fr);
    CHECK(again.clean());
}

static void testStableOrderSameFrame() {
    std::vector<In> in = {
        {10, 1, false, true},
        {10, 1, false, false},
        {10, 1, false, true},
        {5, 3, true, true},
    };
    std::vector<FF> fx;
    double fr = 240;
    repair(in, fx, fr);
    CHECK(in.size() == 4);
    CHECK(in[0].frame == 5);
    CHECK(in[1].down && in[2].down == false && in[3].down);
}

static void testFrameFixes() {
    float nan = std::numeric_limits<float>::quiet_NaN();
    float inf = std::numeric_limits<float>::infinity();
    std::vector<In> in;
    std::vector<FF> fx = {fix(30), fix(10), fix(10, 9, 9), fix(20, nan, 1), fix(25, 1, inf), fix(-3)};
    double fr = 240;
    auto r = repair(in, fx, fr);
    CHECK(r.invalidFixes == 3);
    CHECK(r.outOfOrderFixes == 1);
    CHECK(r.duplicateFixes == 1);
    CHECK(fx.size() == 2);
    CHECK(fx[0].frame == 10 && fx[0].p1.pos.x == 9);
    CHECK(fx[1].frame == 30);
}

static void testNonFiniteFixData() {
    auto rotation = fix(1);
    auto velocity = fix(2);
    rotation.p1.rotation = std::numeric_limits<float>::infinity();
    velocity.p2.yVelocity = std::numeric_limits<double>::quiet_NaN();
    std::vector<FF> fixes = {rotation, velocity, fix(3)};
    Report report;
    repairFrameFixes(fixes, report);
    CHECK(report.invalidFixes == 2 && fixes.size() == 1 && fixes[0].frame == 3);
}

static void testFramerate() {
    std::vector<In> in;
    std::vector<FF> fx;
    double fr = 0;
    auto r = repair(in, fx, fr);
    CHECK(r.badFramerate && fr == 240.0);
    fr = std::numeric_limits<double>::quiet_NaN();
    r = repair(in, fx, fr);
    CHECK(r.badFramerate && fr == 240.0);
    fr = 360;
    r = repair(in, fx, fr);
    CHECK(!r.badFramerate && fr == 360.0);
    fr = std::numeric_limits<double>::max();
    r = repair(in, fx, fr);
    CHECK(r.badFramerate && fr == 240.0);
    CHECK(graceFrames(std::numeric_limits<double>::max()) == 7200);
}

static void testShift() {
    std::vector<In> in = {{0, 1, false, true}, {1, 1, false, false}, {10, 1, false, true}};
    std::vector<FF> fx = {fix(0), fix(5)};
    auto copy = in;
    auto fcopy = fx;
    size_t clamped = shiftFrames(in, fx, -2);
    CHECK(clamped == 2);
    CHECK(in[0].frame == 0 && in[1].frame == 1 && in[2].frame == 8);
    CHECK(fx[0].frame == 0 && fx[1].frame == 3);
    CHECK(sorted(in));
    in = copy;
    fx = fcopy;
    clamped = shiftFrames(in, fx, 3);
    CHECK(clamped == 0);
    CHECK(in[0].frame == 3 && in[2].frame == 13 && fx[1].frame == 8);
}

static void testFrameBounds() {
    std::vector<In> inputs = {{0, 1, false, true}, {1, 1, false, false},
                              {std::numeric_limits<uint64_t>::max(), 1, false, true}};
    std::vector<FF> fixes;
    double fps = 240;
    auto report = repair(inputs, fixes, fps);
    CHECK(report.invalidFrames == 1 && inputs.size() == 2);
    inputs.push_back({static_cast<uint64_t>(std::numeric_limits<int>::max()), 1, false, true});
    CHECK(shiftInputs(inputs, std::numeric_limits<int>::max()) == 2);
    CHECK(inputs.back().frame == static_cast<uint64_t>(std::numeric_limits<int>::max()));
    CHECK(shiftInputs(inputs, std::numeric_limits<int>::min()) == 3);
    CHECK(inputs[0].frame == 1 && inputs.back().frame == 1);
    fixes = {fix(0), fix(std::numeric_limits<int>::max())};
    CHECK(shiftFixes(fixes, 1) == 1);
    CHECK(fixes.back().frame == std::numeric_limits<int>::max());
}

static void testGraceFrames() {
    CHECK(graceFrames(240) == 7200);
    CHECK(graceFrames(60) == 1800);
    CHECK(graceFrames(0) == 7200);
    CHECK(graceFrames(std::numeric_limits<double>::quiet_NaN()) == 7200);
}

static void testWatchCompletion() {
    TrialWatch w;
    w.start(500, 720);
    for (uint64_t f = 0; f < 300; ++f)
        CHECK(w.observe(f, false, false).signal == Signal::Running);
    auto o = w.observe(301, true, false);
    CHECK(o.signal == Signal::Reached && o.frame == 301);
    CHECK(!w.active());
}

static void testWatchConsumedNeedsGrace() {
    TrialWatch w;
    w.start(100, 50);
    for (uint64_t f = 0; f < 100; ++f)
        CHECK(w.observe(f, false, f > 90).signal == Signal::Running);
    for (uint64_t f = 100; f < 150; ++f)
        CHECK(w.observe(f, false, true).signal == Signal::Running);
    auto o = w.observe(150, false, true);
    CHECK(o.signal == Signal::Exhausted && o.frame == 150);
}

static void testWatchDeathAfterLastInput() {
    TrialWatch w;
    w.start(100, 50);
    for (uint64_t f = 0; f <= 120; ++f)
        CHECK(w.observe(f, false, f >= 100).signal == Signal::Running);
    auto o = w.observe(2, false, false);
    CHECK(o.signal == Signal::Died && o.frame == 120);
}

static void testWatchRewindTolerance() {
    TrialWatch w;
    w.start(1000, 50);
    CHECK(w.observe(100, false, false).signal == Signal::Running);
    CHECK(w.observe(97, false, false).signal == Signal::Running);
    CHECK(w.observe(101, false, false).signal == Signal::Running);
    CHECK(w.peak() == 101);
    CHECK(w.observe(96, false, false).signal == Signal::Died);
    w.start(0, 10);
    auto max = std::numeric_limits<uint64_t>::max();
    CHECK(w.observe(max - 1, false, true).signal == Signal::Running);
    CHECK(w.observe(max, false, true).signal == Signal::Running);
    CHECK(w.observe(max - 10, false, false).signal == Signal::Died);
}

static void testWatchInactiveIgnores() {
    TrialWatch w;
    CHECK(!w.active());
    CHECK(w.observe(5, true, true).signal == Signal::Running);
    w.start(10, 5);
    CHECK(w.observe(20, true, true).signal == Signal::Reached);
    CHECK(w.observe(0, false, false).signal == Signal::Running);
    w.start(10, 5);
    CHECK(w.active() && w.peak() == 0);
}

static void testShiftInputClamp() {
    std::vector<In> in = {{0, 1, false, true}, {1, 1, false, false}, {2, 1, false, true}, {9, 1, false, false}};
    std::vector<FF> fx;
    size_t clamped = shiftFrames(in, fx, -3);
    CHECK(clamped == 2);
    CHECK(in[0].frame == 0 && in[1].frame == 1 && in[2].frame == 1 && in[3].frame == 6);

    std::vector<In> up = {{0, 1, false, true}, {4, 1, false, false}};
    clamped = shiftFrames(up, fx, 2);
    CHECK(clamped == 0 && up[0].frame == 2 && up[1].frame == 6);
}

static void testFixStyle() {
    std::vector<In> in = {{5, 1, false, true}, {9, 1, false, false}, {20, 1, false, true}};
    std::vector<FF> none;
    CHECK(inferFixStyle(in, none) == FixStyle::None);

    std::vector<FF> perInput = {fix(5), fix(5), fix(9), fix(20)};
    CHECK(inferFixStyle(in, perInput) == FixStyle::Input);

    std::vector<FF> perFrame;
    for (int f = 5; f < 40; ++f)
        perFrame.push_back(fix(f));
    CHECK(inferFixStyle(in, perFrame) == FixStyle::Frame);
}

static void testFuzz() {
    std::mt19937 rng(1234);
    for (int iter = 0; iter < 3000; ++iter) {
        std::vector<In> in;
        int n = rng() % 60;
        for (int i = 0; i < n; ++i)
            in.emplace_back(rng() % 200, static_cast<uint8_t>(rng() % 6), rng() % 2, rng() % 2);
        std::vector<FF> fx;
        int m = rng() % 20;
        for (int i = 0; i < m; ++i) {
            float x = (rng() % 10 == 0) ? std::numeric_limits<float>::quiet_NaN() : static_cast<float>(rng() % 100);
            fx.push_back(fix(static_cast<int>(rng() % 100) - 5, x, 1));
        }
        double fr = 240;
        auto copyIn = in;
        auto copyFx = fx;
        auto preview = analyze(in, fx, fr);
        CHECK(in.size() == copyIn.size() && fx.size() == copyFx.size());
        auto r = repair(in, fx, fr);
        CHECK(r.changes() == preview.changes());
        CHECK(sorted(in));
        for (auto const& i : in) CHECK(i.button >= 1 && i.button <= 3);
        for (size_t i = 1; i < fx.size(); ++i) CHECK(fx[i].frame > fx[i - 1].frame);
        bool held[2][4] = {};
        for (auto const& i : in) {
            bool& h = held[i.player2][i.button];
            if (!i.down) CHECK(h);
            h = i.down;
        }
        auto again = analyze(in, fx, fr);
        CHECK(again.clean());
        CHECK(in.size() <= copyIn.size());
    }
}


namespace sim {

constexpr float kSpeed = 1.3f;
constexpr float kGravity = 0.35f;
constexpr float kJump = 5.6f;
constexpr float kSpikeHeight = 33.f;

struct State {
    float x = 0.f;
    float y = 0.f;
    float vy = 0.f;
    bool grounded = true;
    bool queued = false;
};

struct Spike {
    float x0, x1, h;
};

struct Laser {
    float x0, x1;
    int from, to;
};

struct Level {
    std::vector<Spike> spikes;
    std::vector<Laser> lasers;
    float endX = 0.f;
};

static bool step(State& s, Level const& lv, int index) {
    if (s.grounded && s.queued) {
        s.vy = kJump;
        s.grounded = false;
    }
    s.queued = false;
    s.vy -= kGravity;
    s.y += s.vy;
    if (s.y <= 0.f) {
        s.y = 0.f;
        s.vy = 0.f;
        s.grounded = true;
    }
    s.x += kSpeed;

    for (auto const& sp : lv.spikes)
        if (s.x >= sp.x0 && s.x <= sp.x1 && s.y < sp.h)
            return true;
    for (auto const& l : lv.lasers)
        if (s.x >= l.x0 && s.x <= l.x1 && (index < l.from || index > l.to))
            return true;
    return false;
}

struct Frame {
    State before;
    State after;
};

static std::vector<Frame> physical(Level const& lv, std::vector<int> const& presses, int steps) {
    std::vector<Frame> out;
    State s;
    size_t next = 0;
    for (int t = 0; t < steps; ++t) {
        while (next < presses.size() && presses[next] == t) {
            s.queued = true;
            ++next;
        }
        Frame f;
        f.before = s;
        step(s, lv, t);
        f.after = s;
        out.push_back(f);
    }
    return out;
}

static Level buildLevel(std::vector<int> const& presses, int steps) {
    Level empty;
    empty.endX = 1e9f;
    auto frames = physical(empty, presses, steps);

    Level lv;
    for (int p : presses) {
        int first = -1, last = -1;
        for (int t = p; t < p + 40 && t < steps; ++t) {
            if (frames[t].after.y >= kSpikeHeight) {
                if (first < 0) first = t;
                last = t;
            }
        }
        lv.spikes.push_back({frames[first].after.x, frames[last].after.x, kSpikeHeight});
    }

    for (size_t i : {size_t(3), size_t(6)}) {
        int from = presses[i] + 45;
        int to = from + 3;
        lv.lasers.push_back({frames[from].after.x, frames[to].after.x, from, to});
    }

    lv.endX = frames[steps - 1].after.x;
    return lv;
}

}

struct Macro {
    std::vector<In> inputs;
    std::vector<FF> fixes;
};

static Macro recordOld(sim::Level const& lv, std::vector<int> const& presses, int steps, int c, int d, bool withFixes) {
    Macro m;
    for (int p : presses) {
        m.inputs.emplace_back(static_cast<uint64_t>(p - d - c), 1, false, true);
        m.inputs.emplace_back(static_cast<uint64_t>(p + 5 - d - c), 1, false, false);
    }

    if (withFixes) {
        auto frames = sim::physical(lv, presses, steps);
        int start = presses.front() - d;
        for (int t = start; t < steps; ++t)
            m.fixes.push_back(fix(t - c, frames[t].before.x, frames[t].before.y));
    }
    return m;
}

struct Harness {
    sim::Level level;
    std::vector<In> base;
    std::vector<FF> fixes;
    Trace trace;
    bool traced = false;
    size_t runs = 0;

    Outcome run(Candidate const& c) {
        ++runs;
        auto inputs = applyCandidate(base, c);
        std::vector<FF> active;
        if (c.withFixes)
            active = applyFixShift(fixes, c);

        sim::State s;
        size_t ia = 0, ifx = 0;
        AlignmentMonitor mon;
        if (traced)
            mon.start(&trace, 240.0);

        int maxFrame = static_cast<int>(inputs.back().frame) + 720;
        bool completed = false;
        int stop = 0;

        for (int f = 0; f <= maxFrame; ++f) {
            while (ia < inputs.size() && inputs[ia].frame <= static_cast<uint64_t>(f)) {
                if (inputs[ia].down && inputs[ia].button == 1)
                    s.queued = true;
                ++ia;
            }
            while (ifx < active.size() && active[ifx].frame <= f) {
                s.x = active[ifx].p1.pos.x;
                s.y = active[ifx].p1.pos.y;
                float next = ifx + 1 < active.size() ? active[ifx + 1].p1.pos.y : s.y;
                s.vy = s.y <= 0.f ? 0.f : (next - s.y) + sim::kGravity;
                s.grounded = s.y <= 0.f;
                ++ifx;
            }

            Sample smp;
            smp.frame = f;
            smp.x1 = s.x;
            smp.y1 = s.y;
            if (traced)
                mon.observe(smp);

            if (traced && c.abortOnDivergence && mon.allDead() && mon.observed() >= 10) {
                stop = f;
                break;
            }

            if (sim::step(s, level, f)) {
                stop = f;
                break;
            }
            if (s.x >= level.endX) {
                completed = true;
                stop = f;
                break;
            }
            stop = f;
        }

        Outcome o;
        o.traced = traced;
        Alignment al;
        if (traced) {
            al = mon.best();
            o.alignShift = al.shift;
            o.alignAgree = al.agree;
        }

        o.reachedEnd = completed;
        if (completed)
            o.progress = static_cast<uint64_t>(stop);
        else if (traced)
            o.progress = al.valid ? static_cast<uint64_t>(al.lastGood) : 0;
        else
            o.progress = static_cast<uint64_t>(stop);
        return o;
    }
};

static std::vector<int> defaultPresses() {
    std::vector<int> p;
    for (int i = 0; i < 10; ++i)
        p.push_back(40 + 60 * i);
    return p;
}

static constexpr int kSteps = 700;

static Decision solve(Harness& h, bool traced, bool hasFixes, size_t maxTrials = 90) {
    h.traced = traced;
    if (traced)
        h.trace = traceFromFixes(h.fixes);

    Planner<In>::Options opt;
    opt.traced = traced;
    opt.hasFixes = hasFixes;
    opt.maxTrials = maxTrials;
    Planner<In> planner(h.base, opt);

    Candidate c;
    int guard = 0;
    while (planner.next(c)) {
        planner.report(h.run(c));
        if (++guard > 1000)
            break;
    }
    return planner.decision();
}

static Harness makeHarness(int c, int d, bool withFixes) {
    auto presses = defaultPresses();
    Harness h;
    h.level = sim::buildLevel(presses, kSteps);
    auto m = recordOld(h.level, presses, kSteps, c, d, withFixes);
    h.base = m.inputs;
    h.fixes = m.fixes;
    return h;
}

static void testSimulatorIsConsistent() {
    auto presses = defaultPresses();
    auto lv = sim::buildLevel(presses, kSteps);
    auto frames = sim::physical(lv, presses, kSteps);
    sim::State s;
    size_t next = 0;
    bool died = false;
    for (int t = 0; t < kSteps; ++t) {
        while (next < presses.size() && presses[next] == t) {
            s.queued = true;
            ++next;
        }
        if (sim::step(s, lv, t))
            died = true;
    }
    CHECK(!died);
    CHECK(s.x >= lv.endX);

    for (int delta : {-1, 1}) {
        std::vector<int> shifted = presses;
        shifted[2] += delta;
        sim::State q;
        size_t n = 0;
        bool dead = false;
        for (int t = 0; t < kSteps && !dead; ++t) {
            while (n < shifted.size() && shifted[n] == t) {
                q.queued = true;
                ++n;
            }
            dead = sim::step(q, lv, t);
        }
        CHECK(dead);
    }
}

static void testTraceBasics() {
    Trace t;
    Sample a;
    a.frame = 10;
    a.x1 = 1;
    t.add(a);
    a.frame = 12;
    t.add(a);
    a.frame = 11;
    a.x1 = 7;
    t.add(a);
    a.frame = 11;
    a.x1 = 8;
    t.add(a);

    CHECK(t.size() == 3);
    CHECK(t.firstFrame() == 10 && t.lastFrame() == 12);
    Sample out;
    CHECK(t.find(11, out) && out.x1 == 8);
    CHECK(!t.find(13, out));
    CHECK(!t.find(9, out));
}

static void testTolerance() {
    CHECK(tolerance(240) == kBaseTolerance);
    CHECK(tolerance(480) < tolerance(240));
    CHECK(tolerance(60) > tolerance(240));
    CHECK(tolerance(0) == kBaseTolerance);
    CHECK(tolerance(1e9) >= 0.05);
}

static void testMonitorFindsShift() {
    for (int c : {-5, -2, 0, 1, 3, 7}) {
        std::vector<FF> fx;
        for (int r = 100; r < 400; ++r)
            fx.push_back(fix(r, 1.3f * static_cast<float>(r + c), 0.f));
        auto trace = traceFromFixes(fx);

        AlignmentMonitor mon;
        mon.start(&trace, 240.0);
        for (int f = 100; f < 300; ++f) {
            Sample s;
            s.frame = f;
            s.x1 = 1.3f * static_cast<float>(f);
            mon.observe(s);
        }
        auto best = mon.best();
        CHECK(best.valid && best.shift == c && best.alive);
        CHECK(mon.aliveCount() == 1);
    }
}

static void testMonitorIgnoresRepeatedFrames() {
    std::vector<FF> fx;
    for (int r = 0; r < 100; ++r)
        fx.push_back(fix(r, 1.3f * static_cast<float>(r), 0.f));
    auto trace = traceFromFixes(fx);
    AlignmentMonitor mon;
    mon.start(&trace, 240.0);
    for (int f = 0; f < 40; ++f) {
        Sample sample;
        sample.frame = f;
        sample.x1 = 1.3f * static_cast<float>(f);
        mon.observe(sample);
        mon.observe(sample);
    }
    CHECK(mon.observed() == 40);
    CHECK(mon.best().valid && mon.best().shift == 0);
}

static void testMonitorDeath() {
    std::vector<FF> fx;
    for (int r = 0; r < 300; ++r)
        fx.push_back(fix(r, 1.3f * static_cast<float>(r), 0.f));
    auto trace = traceFromFixes(fx);

    AlignmentMonitor mon;
    mon.start(&trace, 240.0);
    for (int f = 0; f < 100; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        mon.observe(s);
    }
    CHECK(!mon.allDead());

    for (int f = 100; f < 110; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        s.y1 = 40.f;
        mon.observe(s);
    }
    CHECK(mon.allDead());
    auto best = mon.best();
    CHECK(best.valid && best.shift == 0 && !best.alive);
    CHECK(best.lastGood == 99 && best.failFrame == 100);
}

static void testMonitorIgnoresSingleGlitch() {
    std::vector<FF> fx;
    for (int r = 0; r < 300; ++r)
        fx.push_back(fix(r, 1.3f * static_cast<float>(r), 0.f));
    auto trace = traceFromFixes(fx);

    AlignmentMonitor mon;
    mon.start(&trace, 240.0);
    for (int f = 0; f < 200; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        if (f == 50)
            s.y1 = 9.f;
        mon.observe(s);
    }
    auto best = mon.best();
    CHECK(best.valid && best.alive && best.shift == 0);
}

static void testMonitorDualUsesP2() {
    std::vector<FF> fx;
    for (int r = 0; r < 100; ++r) {
        auto f = fix(r, 1.3f * static_cast<float>(r), 0.f);
        f.p2.pos = {1.3f * static_cast<float>(r), 10.f};
        fx.push_back(f);
    }
    auto trace = traceFromFixes(fx);

    AlignmentMonitor mon;
    mon.start(&trace, 240.0);
    for (int f = 0; f < 50; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        s.x2 = s.x1;
        s.y2 = 10.f;
        s.dual = true;
        mon.observe(s);
    }
    CHECK(mon.best().alive);

    AlignmentMonitor bad;
    bad.start(&trace, 240.0);
    for (int f = 0; f < 50; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        s.x2 = s.x1;
        s.y2 = 14.f;
        s.dual = true;
        bad.observe(s);
    }
    CHECK(bad.allDead());

    AlignmentMonitor single;
    single.start(&trace, 240.0);
    for (int f = 0; f < 50; ++f) {
        Sample s;
        s.frame = f;
        s.x1 = 1.3f * static_cast<float>(f);
        s.y2 = 99.f;
        single.observe(s);
    }
    CHECK(single.best().alive);
}

static void testApplyCandidate() {
    std::vector<In> base = {{10, 1, false, true}, {20, 1, false, false}, {30, 1, false, true}};
    Candidate c;
    c.inputShift = 2;
    c.edits = {{1, -3}, {2, 4}};
    auto out = applyCandidate(base, c);
    CHECK(out[0].frame == 12 && out[1].frame == 19 && out[2].frame == 36);
    CHECK(base[1].frame == 20);

    Candidate neg;
    neg.inputShift = -20;
    out = applyCandidate(base, neg);
    CHECK(out[0].frame == 1 && out[1].frame == 1 && out[2].frame == 10);
    CHECK(sorted(out));

    Candidate bad;
    bad.edits = {{99, 5}};
    out = applyCandidate(base, bad);
    CHECK(out[0].frame == 10);

    std::vector<FF> fx = {fix(5), fix(9)};
    Candidate f;
    f.fixShift = -7;
    auto shifted = applyFixShift(fx, f);
    CHECK(shifted[0].frame == 0 && shifted[1].frame == 2);
}

static void testGlobalOrder() {
    auto order = globalOrder(0);
    CHECK(order.size() == 16);
    CHECK(order[0] == -1 && order[1] == 1);

    order = globalOrder(3);
    CHECK(order[0] == 3);
    std::unordered_set<int> seen(order.begin(), order.end());
    CHECK(seen.size() == 16 && !seen.count(0));
}

static void expectRepair(int c, int d, bool traced) {
    auto h = makeHarness(c, d, traced);
    auto decision = solve(h, traced, traced);

    CHECK(decision.tested);
    CHECK(decision.verified);
    CHECK(decision.inputShift == c + d);
    if (traced)
        CHECK(decision.fixShift == c);
    CHECK(decision.edits.empty());
    CHECK(decision.changed == (c != 0 || d != 0));
    if (traced)
        CHECK(decision.pure);
}

static void testRepairsCounterLag() {
    expectRepair(2, 0, true);
    expectRepair(-2, 0, true);
    expectRepair(1, 0, true);
    expectRepair(5, 0, true);
}

static void testRepairsInputDelay() {
    expectRepair(0, 2, true);
    expectRepair(0, -2, true);
}

static void testRepairsMixed() {
    expectRepair(-1, 2, true);
    expectRepair(2, 2, true);
    expectRepair(3, -1, true);
}

static void testVanillaRepair() {
    for (int c : {2, -2, 1, 4}) {
        auto h = makeHarness(c, 0, false);
        auto decision = solve(h, false, false);
        CHECK(decision.verified);
        CHECK(decision.inputShift == c);
        CHECK(decision.edits.empty());
    }

    auto h = makeHarness(0, 3, false);
    auto decision = solve(h, false, false);
    CHECK(decision.verified && decision.inputShift == 3);
}

static void testPerfectMacroUntouched() {
    for (bool traced : {true, false}) {
        auto h = makeHarness(0, 0, traced);
        auto decision = solve(h, traced, traced);
        CHECK(decision.verified && decision.baselineOk);
        CHECK(!decision.changed);
        CHECK(decision.trials == 1);
        CHECK(h.runs == 1);
    }
}

static void testBaselineOkNeedsFixShiftOnly() {
    auto h = makeHarness(2, 0, true);
    for (auto& in : h.base)
        in.frame += 2;
    auto decision = solve(h, true, true);
    CHECK(decision.verified);
    CHECK(decision.inputShift == 0 && decision.fixShift == 2);
    CHECK(decision.changed);
}

static void testLocalRepairTraced() {
    for (int shiftDelta : {1, -1}) {
        auto h = makeHarness(0, 0, true);
        size_t victim = 8;
        h.base[victim].frame += shiftDelta;
        auto decision = solve(h, true, true);
        CHECK(decision.verified);
        CHECK(decision.inputShift == 0);
        CHECK(decision.edits.size() == 1);
        if (decision.edits.size() == 1) {
            CHECK(decision.edits[0].index == victim);
            CHECK(decision.edits[0].delta == -shiftDelta);
        }
        CHECK(decision.pure);
    }
}

static void testLocalRepairWithLag() {
    auto h = makeHarness(2, 0, true);
    size_t victim = 12;
    h.base[victim].frame += 1;
    auto decision = solve(h, true, true);
    CHECK(decision.verified);
    CHECK(decision.inputShift == 2 && decision.fixShift == 2);
    CHECK(decision.edits.size() == 1 && decision.edits[0].index == victim && decision.edits[0].delta == -1);
}

static void testLocalRepairVanilla() {
    auto h = makeHarness(0, 0, false);
    size_t victim = 10;
    h.base[victim].frame += 1;
    auto decision = solve(h, false, false);
    CHECK(decision.verified);
    CHECK(decision.edits.size() == 1);
    if (decision.edits.size() == 1) {
        CHECK(decision.edits[0].index == victim && decision.edits[0].delta == -1);
    }
}

static void testTwoSeparateCorruptions() {
    auto h = makeHarness(0, 0, true);
    h.base[4].frame += 1;
    h.base[14].frame -= 1;
    auto decision = solve(h, true, true);
    CHECK(decision.verified);
    CHECK(decision.edits.size() == 2);
}

static void testUnfixableDoesNotInventFix() {
    auto h = makeHarness(2, 0, true);
    float ghostX = h.level.spikes[5].x1 + 25.f;
    h.level.spikes.push_back({ghostX, ghostX + 6.f, 5.f});
    auto decision = solve(h, true, true);
    CHECK(!decision.verified);
    CHECK(decision.tested);
    CHECK(decision.trials <= 90);
    CHECK(decision.inputShift == 2);
    CHECK(decision.edits.empty());
}

static void testUnfixableVanillaFinishes() {
    auto h = makeHarness(0, 0, false);
    float ghostX = h.level.spikes[5].x1 + 25.f;
    h.level.spikes.push_back({ghostX, ghostX + 6.f, 5.f});
    auto decision = solve(h, false, false, 40);
    CHECK(!decision.verified);
    CHECK(decision.trials <= 40);
}

static void testTrialBudget() {
    auto h = makeHarness(0, 0, false);
    float ghostX = h.level.spikes[5].x1 + 25.f;
    h.level.spikes.push_back({ghostX, ghostX + 6.f, 5.f});
    auto decision = solve(h, false, false, 12);
    CHECK(decision.trials <= 13);
    CHECK(h.runs <= 13);
}

static void testTracedIsFasterThanBlindSearch() {
    auto traced = makeHarness(2, 0, true);
    auto tracedDecision = solve(traced, true, true);
    CHECK(tracedDecision.verified);
    CHECK(tracedDecision.trials <= 8);
}

static void testEmptyAndTinyInputs() {
    Planner<In>::Options opt;
    Planner<In> empty({}, opt);
    Candidate c;
    CHECK(!empty.next(c));
    CHECK(empty.done());
    CHECK(!empty.decision().tested);

    Planner<In> one({{10, 1, false, true}}, opt);
    CHECK(one.next(c));
    CHECK(!one.next(c));
    Outcome o;
    o.reachedEnd = true;
    o.progress = 100;
    one.report(o);
    CHECK(one.done());
    CHECK(one.decision().verified);
}

static void testInconclusiveIsNotVerified() {
    Planner<In>::Options opt;
    Planner<In> planner({{10, 1, false, true}, {20, 1, false, false}}, opt);
    Candidate candidate;
    CHECK(planner.next(candidate));
    Outcome outcome;
    outcome.inconclusive = true;
    outcome.progress = 7220;
    planner.report(outcome);
    CHECK(planner.done());
    CHECK(planner.decision().baselineInconclusive);
    CHECK(planner.decision().inconclusiveTrials == 1);
    CHECK(!planner.decision().verified && !planner.decision().changed);
}

static void testInconclusiveCandidateCount() {
    Planner<In>::Options options;
    options.maxTrials = 3;
    Planner<In> planner({{10, 1, false, true}, {20, 1, false, false}}, options);
    Candidate candidate;
    CHECK(planner.next(candidate));
    planner.report(Outcome{});
    CHECK(planner.next(candidate));
    Outcome timeout;
    timeout.inconclusive = true;
    planner.report(timeout);
    while (planner.next(candidate))
        planner.report(Outcome{});
    CHECK(planner.decision().inconclusiveTrials == 1);
    CHECK(!planner.decision().verified);
}

static void testPlannerIgnoresStrayReport() {
    Planner<In>::Options opt;
    Planner<In> p({{10, 1, false, true}, {20, 1, false, false}}, opt);
    Outcome o;
    o.reachedEnd = true;
    p.report(o);
    CHECK(p.trials() == 0 && !p.done());
}

static void testNoGradientStopsEarly() {
    Planner<In>::Options opt;
    opt.maxLocalRounds = 0;
    std::vector<In> base = {{50, 1, false, true}, {60, 1, false, false}};
    Planner<In> p(base, opt);
    Candidate c;
    int runs = 0;
    while (p.next(c)) {
        Outcome o;
        o.progress = 100;
        p.report(o);
        ++runs;
    }
    CHECK(runs == 10);
    CHECK(p.done());
    CHECK(!p.decision().verified && !p.decision().improved);
}

static void testGradientKeepsSearching() {
    Planner<In>::Options opt;
    opt.maxLocalRounds = 0;
    std::vector<In> base = {{50, 1, false, true}, {60, 1, false, false}};
    Planner<In> p(base, opt);
    Candidate c;
    int runs = 0;
    while (p.next(c)) {
        Outcome o;
        o.progress = runs == 5 ? 400 : 100;
        p.report(o);
        ++runs;
    }
    CHECK(runs == 17);
    CHECK(p.decision().improved && !p.decision().verified);
}


static void testPlannerFuzz() {
    std::mt19937 rng(777);
    for (int iter = 0; iter < 2000; ++iter) {
        std::vector<In> base;
        int n = 1 + rng() % 40;
        uint64_t frame = 5;
        for (int i = 0; i < n; ++i) {
            frame += 1 + rng() % 40;
            base.emplace_back(frame, static_cast<uint8_t>(1 + rng() % 3), rng() % 2, i % 2 == 0);
        }

        Planner<In>::Options opt;
        opt.traced = rng() % 2;
        opt.hasFixes = rng() % 2;
        opt.maxTrials = 5 + rng() % 60;
        opt.maxLocalRounds = rng() % 8;
        Planner<In> planner(base, opt);

        Candidate c;
        size_t runs = 0;
        while (planner.next(c)) {
            CHECK(c.inputShift >= -kMaxInputShift && c.inputShift <= kMaxInputShift);
            for (auto const& e : c.edits)
                CHECK(e.index < base.size());
            auto applied = applyCandidate(base, c);
            CHECK(applied.size() == base.size() && sorted(applied));
            for (auto const& in : applied)
                CHECK(in.frame < 100000);

            Outcome o;
            o.traced = opt.traced;
            o.reachedEnd = rng() % 25 == 0;
            o.progress = rng() % 2000;
            o.alignShift = static_cast<int>(rng() % 25) - 12;
            o.alignAgree = rng() % 60;
            planner.report(o);

            if (++runs > opt.maxTrials + 3)
                break;
        }

        CHECK(runs <= opt.maxTrials + 3);
        CHECK(planner.done());
        auto d = planner.decision();
        CHECK(d.trials == runs);
        for (auto const& e : d.edits)
            CHECK(e.index < base.size());
    }
}

// Stands in for the game: the level is passed only when every real input is on the frame in `truth`.
static Outcome matchOracle(std::vector<In> trial, std::vector<In> const& truth) {
    dropStrayReleases(trial);
    size_t i = 0;
    while (i < truth.size() && i < trial.size() && trial[i].frame == truth[i].frame &&
           trial[i].down == truth[i].down)
        ++i;

    Outcome o;
    o.reachedEnd = i == truth.size() && trial.size() == truth.size();
    if (i < truth.size() && i < trial.size())
        o.progress = std::min(truth[i].frame, trial[i].frame);
    else
        o.progress = truth.back().frame;
    return o;
}

static Decision drive(Planner<In>& planner,
                      std::vector<In> const& base,
                      std::vector<In> const& truth,
                      int limit = 100000) {
    Candidate c;
    for (int i = 0; i < limit && planner.next(c); ++i)
        planner.report(matchOracle(applyCandidate(base, c), truth));
    return planner.decision();
}

// A practice style recording: a stray release wherever a checkpoint was loaded.
static std::vector<In> practiceMacro(int presses, int perCheckpoint) {
    std::vector<In> out;
    uint64_t frame = 20;
    for (int i = 0; i < presses; ++i) {
        if (i > 0 && i % perCheckpoint == 0)
            out.emplace_back(frame - 10, 1, false, false);
        out.emplace_back(frame, 1, false, true);
        out.emplace_back(frame + 6, 1, false, false);
        frame += 40;
    }
    return out;
}

static void shiftFrom(std::vector<In>& inputs, uint64_t frame, int delta) {
    for (auto& input : inputs) {
        if (input.frame >= frame)
            input.frame += static_cast<uint64_t>(static_cast<int64_t>(delta));
    }
}

static void testStrayReleases() {
    auto macro = practiceMacro(12, 4);
    auto kept = macro;
    Report report;
    repairInputs(kept, report, true);
    CHECK(kept.size() == macro.size());
    CHECK(report.orphanReleases == 0 && report.clean());
    CHECK(report.strayReleaseFrames.size() == 2);

    auto dropped = macro;
    CHECK(dropStrayReleases(dropped) == 2);
    CHECK(dropped.size() == macro.size() - 2);
}

static void testInputHash() {
    auto a = practiceMacro(4, 2);
    auto b = a;
    CHECK(inputHash(a) == inputHash(b));
    ++b.back().frame;
    CHECK(inputHash(a) != inputHash(b));
}

static void testTailEdits() {
    std::vector<In> base = {{10, 1, false, true}, {20, 1, false, false}, {30, 1, false, true}};
    Candidate c;
    c.edits = {{1, 2, true}};
    auto out = applyCandidate(base, c);
    CHECK(out[0].frame == 10 && out[1].frame == 22 && out[2].frame == 32);

    c.edits = {{1, 2, true}, {2, -1, false}};
    out = applyCandidate(base, c);
    CHECK(out[1].frame == 22 && out[2].frame == 31);
}

static void testRepairsOffsetsAfterCheckpoints() {
    auto recorded = practiceMacro(120, 10);
    Report report;
    repairInputs(recorded, report, true);
    CHECK(report.strayReleaseFrames.size() == 11);

    auto truth = recorded;
    shiftFrom(truth, report.strayReleaseFrames[2], 1);
    shiftFrom(truth, report.strayReleaseFrames[5], -1);
    shiftFrom(truth, report.strayReleaseFrames[8], 2);
    dropStrayReleases(truth);

    Planner<In>::Options options;
    options.boundaries = report.strayReleaseFrames;
    Planner<In> planner(recorded, options);
    auto decision = drive(planner, recorded, truth);
    CHECK(decision.verified);
    CHECK(decision.trials < 150);
}

static void testRepairsNarrowWindows() {
    auto recorded = practiceMacro(80, 100);
    auto truth = recorded;
    for (size_t i : {size_t(20), size_t(58), size_t(97), size_t(140)})
        truth[i].frame += i % 2 ? 1 : -2;

    Planner<In> planner(recorded, {});
    auto decision = drive(planner, recorded, truth);
    CHECK(decision.verified);
    CHECK(decision.edits.size() == 4);
}

static void testResume() {
    auto recorded = practiceMacro(60, 100);
    auto truth = recorded;
    truth[30].frame += 1;
    truth[80].frame -= 1;

    Planner<In> first(recorded, {});
    Candidate c;
    for (int i = 0; i < 200 && !first.done() && !first.hasImproved(); ++i) {
        CHECK(first.next(c));
        first.report(matchOracle(applyCandidate(recorded, c), truth));
    }
    CHECK(!first.done());
    CHECK(first.hasImproved());

    Planner<In>::Options options;
    options.resume = first.bestCandidate();
    Planner<In> second(recorded, options);
    CHECK(second.next(c));
    second.report(matchOracle(applyCandidate(recorded, c), truth));
    CHECK(second.next(c));
    CHECK(second.stageName() == "resume");
    second.report(matchOracle(applyCandidate(recorded, c), truth));
    CHECK(second.bestProgress() >= first.bestProgress());
    auto decision = drive(second, recorded, truth);
    CHECK(decision.verified);
}

// Offsets the real macro after some of its checkpoint releases and expects the search to undo it.
static void testFixtureCheckpoints(std::vector<In> recorded) {
    Report report;
    repairInputs(recorded, report, true);
    auto const& marks = report.strayReleaseFrames;
    if (marks.size() < 20)
        return;

    auto truth = recorded;
    shiftFrom(truth, marks[marks.size() / 5], 1);
    shiftFrom(truth, marks[marks.size() / 2], -1);
    shiftFrom(truth, marks[marks.size() * 4 / 5], 1);
    dropStrayReleases(truth);

    Planner<In>::Options options;
    options.boundaries = marks;
    Planner<In> planner(recorded, options);
    auto decision = drive(planner, recorded, truth);
    CHECK(decision.verified);
    std::printf("Fixture checkpoint offsets: %s after %zu trials\n",
                decision.verified ? "solved" : "not solved",
                decision.trials);
}

static void testFixture(char const* path) {
    std::ifstream file(path);
    CHECK(file.is_open());
    if (!file)
        return;

    std::vector<In> inputs;
    uint64_t frame;
    unsigned button, player, down;
    while (file >> frame >> button >> player >> down) {
        CHECK(button >= 1 && button <= kMaxButton && player <= 1 && down <= 1);
        inputs.emplace_back(frame, static_cast<uint8_t>(button), player != 0, down != 0);
    }
    CHECK(file.eof());
    CHECK(!inputs.empty());
    std::vector<FF> fixes;
    double fps = 240;
    auto recorded = inputs;
    auto report = repair(inputs, fixes, fps);
    CHECK(sorted(inputs));
    CHECK(report.invalidButtons == 0);
    testFixtureCheckpoints(recorded);
    auto again = analyze(inputs, fixes, fps);
    CHECK(again.clean());
    CHECK(inferFixStyle(inputs, fixes) == FixStyle::None);
    // Exercise the real input sequence with a deterministic timing oracle.
    // This checks search decisions, while game physics still needs an in-game run.
    if (inputs.size() >= 20 && inputs.front().frame >= 4) {
        size_t victim = inputs.size();
        for (size_t i = inputs.size() / 2; i + 1 < inputs.size(); ++i) {
            if (inputs[i].frame > inputs[i - 1].frame + 1 &&
                inputs[i + 1].frame > inputs[i].frame + 1) {
                victim = i;
                break;
            }
        }
        for (bool local : {false, true}) {
            if (local && victim == inputs.size())
                continue;
            auto corrupted = inputs;
            shiftInputs(corrupted, -3);
            if (local)
                ++corrupted[victim].frame;

            Planner<In>::Options options;
            Planner<In> planner(corrupted, options);
            Candidate candidate;
            while (planner.next(candidate)) {
                auto trial = applyCandidate(corrupted, candidate);
                Outcome outcome;
                size_t i = 0;
                for (; i < inputs.size() && i < trial.size(); ++i) {
                    if (trial[i].frame != inputs[i].frame ||
                        trial[i].button != inputs[i].button ||
                        trial[i].player2 != inputs[i].player2 ||
                        trial[i].down != inputs[i].down)
                        break;
                }
                outcome.reachedEnd = i == inputs.size() && trial.size() == inputs.size();
                outcome.progress = i < inputs.size() ? inputs[i].frame : inputs.back().frame;
                planner.report(outcome);
            }
            auto decision = planner.decision();
            CHECK(decision.verified && decision.inputShift == 3 && decision.fixShift == 0);
            CHECK(decision.edits.size() == (local ? 1 : 0));
        }
    }
    std::printf("Fixture: %zu inputs, %zu stray releases removed, %zu duplicates removed\n",
                report.inputs, report.orphanReleases, report.duplicateInputs);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--fixture") {
        testFixture(argv[2]);
        return failures == 0 ? 0 : 1;
    }
    testReportPages();
    testVersions();
    testCleanMacroUntouched();
    testInputRepairs();
    testStableOrderSameFrame();
    testFrameFixes();
    testNonFiniteFixData();
    testFramerate();
    testShift();
    testFrameBounds();
    testGraceFrames();
    testWatchCompletion();
    testWatchConsumedNeedsGrace();
    testWatchDeathAfterLastInput();
    testWatchRewindTolerance();
    testWatchInactiveIgnores();
    testShiftInputClamp();
    testFixStyle();
    testFuzz();
    testPlannerFuzz();
    testSimulatorIsConsistent();
    testTraceBasics();
    testTolerance();
    testMonitorFindsShift();
    testMonitorIgnoresRepeatedFrames();
    testMonitorDeath();
    testMonitorIgnoresSingleGlitch();
    testMonitorDualUsesP2();
    testApplyCandidate();
    testGlobalOrder();
    testRepairsCounterLag();
    testRepairsInputDelay();
    testRepairsMixed();
    testVanillaRepair();
    testPerfectMacroUntouched();
    testBaselineOkNeedsFixShiftOnly();
    testLocalRepairTraced();
    testLocalRepairWithLag();
    testLocalRepairVanilla();
    testTwoSeparateCorruptions();
    testUnfixableDoesNotInventFix();
    testUnfixableVanillaFinishes();
    testTrialBudget();
    testTracedIsFasterThanBlindSearch();
    testEmptyAndTinyInputs();
    testInconclusiveIsNotVerified();
    testInconclusiveCandidateCount();
    testPlannerIgnoresStrayReport();
    testNoGradientStopsEarly();
    testGradientKeepsSearching();
    testStrayReleases();
    testInputHash();
    testTailEdits();
    testRepairsOffsetsAfterCheckpoints();
    testRepairsNarrowWindows();
    testResume();
    if (failures == 0) std::printf("ALL ENGINE TESTS PASSED\n");
    else std::printf("%d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
