#pragma once

#include <utility>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace macro_repair {

constexpr int kTimingModelVersion = 2600;
constexpr int kMaxButton = 3;
constexpr double kGraceSeconds = 30.0;
constexpr uint64_t kRewindTolerance = 4;
constexpr int kMaxInputShift = 8;
constexpr int kFixShiftWindow = 12;
constexpr double kBaseTolerance = 0.3;
constexpr int kSustain = 2;
constexpr uint64_t kMinAgree = 6;
constexpr uint64_t kReliableAgree = 20;
constexpr size_t kMinTraceSamples = 30;

inline bool validFramerate(double fps) {
    // The game uses an int frame counter, including the post-input timeout.
    return std::isfinite(fps) && fps > 0.0 &&
           fps <= static_cast<double>(std::numeric_limits<int>::max()) / kGraceSeconds;
}

enum class Era { Current, Legacy, Other };

struct VersionInfo {
    Era era = Era::Other;
    int raw = 0;
    std::string text;
};

inline std::string formatVersion(int raw) {
    if (raw <= 0)
        return "unknown";

    return std::to_string(raw / 1000) + "." + std::to_string((raw / 100) % 10) + "." +
           std::to_string(raw % 100);
}

inline VersionInfo describeVersion(std::string const& botName, int version) {
    VersionInfo info;
    info.raw = version;
    info.text = formatVersion(version);

    if (botName != "xdBot" || version <= 0)
        return info;

    info.era = version < kTimingModelVersion ? Era::Legacy : Era::Current;
    return info;
}

struct Report {
    size_t inputs = 0;
    size_t frameFixes = 0;
    size_t outOfOrderInputs = 0;
    size_t invalidButtons = 0;
    size_t invalidFrames = 0;
    size_t duplicateInputs = 0;
    size_t orphanReleases = 0;
    size_t outOfOrderFixes = 0;
    size_t duplicateFixes = 0;
    size_t invalidFixes = 0;
    bool badFramerate = false;
    size_t redundantPresses = 0;
    size_t heldAtEnd = 0;

    size_t changes() const {
        return outOfOrderInputs + invalidButtons + invalidFrames + duplicateInputs + orphanReleases +
               outOfOrderFixes + duplicateFixes + invalidFixes + (badFramerate ? 1 : 0);
    }

    bool clean() const {
        return changes() == 0;
    }
};

template <class In>
void repairInputs(std::vector<In>& inputs, Report& report) {
    report.inputs = inputs.size();

    for (size_t i = 1; i < inputs.size(); ++i) {
        if (inputs[i].frame < inputs[i - 1].frame)
            ++report.outOfOrderInputs;
    }

    if (report.outOfOrderInputs > 0) {
        std::stable_sort(inputs.begin(), inputs.end(), [](In const& a, In const& b) {
            return a.frame < b.frame;
        });
    }

    bool held[2][kMaxButton + 1] = {};
    bool seen[2][kMaxButton + 1] = {};
    uint64_t lastFrame[2][kMaxButton + 1] = {};

    size_t kept = 0;

    for (size_t i = 0; i < inputs.size(); ++i) {
        auto const& input = inputs[i];
        // The game frame counter is a signed int. Frames outside its range cannot play.
        if (static_cast<uintmax_t>(input.frame) > static_cast<uintmax_t>(std::numeric_limits<int>::max())) {
            ++report.invalidFrames;
            continue;
        }
        int button = static_cast<int>(input.button);
        if (button < 1 || button > kMaxButton) {
            ++report.invalidButtons;
            continue;
        }

        int player = input.player2 ? 1 : 0;
        bool sameFrame = seen[player][button] && lastFrame[player][button] == input.frame;

        if (input.down) {
            if (held[player][button]) {
                if (sameFrame) {
                    ++report.duplicateInputs;
                    continue;
                }
                ++report.redundantPresses;
            }
            held[player][button] = true;
        } else {
            if (!held[player][button]) {
                if (sameFrame)
                    ++report.duplicateInputs;
                else
                    ++report.orphanReleases;
                continue;
            }
            held[player][button] = false;
        }

        seen[player][button] = true;
        lastFrame[player][button] = input.frame;
        if (kept != i)
            inputs[kept] = std::move(inputs[i]);
        ++kept;
    }

    for (int player = 0; player < 2; ++player) {
        for (int button = 1; button <= kMaxButton; ++button) {
            if (held[player][button])
                ++report.heldAtEnd;
        }
    }

    inputs.resize(kept);
}

template <class Fx>
void repairFrameFixes(std::vector<Fx>& fixes, Report& report) {
    report.frameFixes = fixes.size();

    size_t kept = 0;
    for (size_t i = 0; i < fixes.size(); ++i) {
        auto const& fix = fixes[i];
        auto validPlayer = [](auto const& player) {
            return std::isfinite(player.pos.x) && std::isfinite(player.pos.y) &&
                   std::isfinite(player.rotation) && std::isfinite(player.xVelocity) &&
                   std::isfinite(player.yVelocity);
        };
        if (fix.frame < 0 || !validPlayer(fix.p1) || !validPlayer(fix.p2)) {
            ++report.invalidFixes;
            continue;
        }
        if (kept > 0 && fix.frame < fixes[kept - 1].frame)
            ++report.outOfOrderFixes;
        if (kept != i)
            fixes[kept] = std::move(fixes[i]);
        ++kept;
    }
    fixes.resize(kept);

    if (report.outOfOrderFixes > 0) {
        std::stable_sort(fixes.begin(), fixes.end(), [](Fx const& a, Fx const& b) {
            return a.frame < b.frame;
        });
    }

    size_t unique = 0;
    for (size_t i = 0; i < fixes.size(); ++i) {
        if (unique > 0 && fixes[unique - 1].frame == fixes[i].frame) {
            fixes[unique - 1] = std::move(fixes[i]);
            ++report.duplicateFixes;
        } else {
            if (unique != i)
                fixes[unique] = std::move(fixes[i]);
            ++unique;
        }
    }
    fixes.resize(unique);
}

template <class In, class Fx>
Report repair(std::vector<In>& inputs, std::vector<Fx>& fixes, double& framerate) {
    Report report;

    if (!validFramerate(framerate)) {
        framerate = 240.0;
        report.badFramerate = true;
    }

    repairInputs(inputs, report);
    repairFrameFixes(fixes, report);
    return report;
}

template <class In, class Fx>
Report analyze(std::vector<In> const& inputs, std::vector<Fx> const& fixes, double framerate) {
    auto inputsCopy = inputs;
    auto fixesCopy = fixes;
    return repair(inputsCopy, fixesCopy, framerate);
}

// Shift a nonnegative frame without overflowing either signed or unsigned types.
template <class Frame>
Frame shiftedFrame(Frame frame, int delta, uint64_t minimum, uint64_t maximum, size_t& clamped) {
    static_assert(std::is_integral_v<Frame>);
    uint64_t value = static_cast<uint64_t>(frame);
    if (value > maximum) {
        ++clamped;
        value = maximum;
    }
    if (delta >= 0) {
        auto amount = static_cast<uint64_t>(delta);
        if (amount > maximum - value) {
            ++clamped;
            return static_cast<Frame>(maximum);
        }
        return static_cast<Frame>(value + amount);
    }
    auto amount = static_cast<uint64_t>(-static_cast<int64_t>(delta));
    if (amount > value || value - amount < minimum) {
        ++clamped;
        return static_cast<Frame>(minimum);
    }
    return static_cast<Frame>(value - amount);
}

template <class In>
size_t shiftInputs(std::vector<In>& inputs, int delta) {
    size_t clamped = 0;
    for (auto& input : inputs) {
        if (input.frame == 0 && delta < 0)
            continue;
        using Frame = decltype(input.frame);
        auto maximum = std::min<uint64_t>(std::numeric_limits<Frame>::max(),
                                          std::numeric_limits<int>::max());
        input.frame = shiftedFrame(input.frame, delta, input.frame > 0 ? 1 : 0, maximum, clamped);
    }
    return clamped;
}

template <class Fx>
size_t shiftFixes(std::vector<Fx>& fixes, int delta) {
    size_t clamped = 0;
    for (auto& fix : fixes) {
        using Frame = decltype(fix.frame);
        if constexpr (std::is_signed_v<Frame>) {
            if (fix.frame < 0) {
                ++clamped;
                fix.frame = 0;
            }
        }
        fix.frame = shiftedFrame(fix.frame, delta, 0, std::numeric_limits<Frame>::max(), clamped);
    }
    return clamped;
}

template <class In, class Fx>
size_t shiftFrames(std::vector<In>& inputs, std::vector<Fx>& fixes, int delta) {
    return shiftInputs(inputs, delta) + shiftFixes(fixes, delta);
}

enum class FixStyle { None, Input, Frame };

template <class In, class Fx>
FixStyle inferFixStyle(std::vector<In> const& inputs, std::vector<Fx> const& fixes) {
    if (fixes.empty())
        return FixStyle::None;

    std::unordered_set<int64_t> inputFrames;
    for (auto const& input : inputs)
        inputFrames.insert(static_cast<int64_t>(input.frame));

    size_t matching = 0;
    for (auto const& fix : fixes) {
        if (inputFrames.count(static_cast<int64_t>(fix.frame)))
            ++matching;
    }

    return matching * 10 >= fixes.size() * 9 ? FixStyle::Input : FixStyle::Frame;
}

struct Sample {
    int64_t frame = 0;
    float x1 = 0.f;
    float y1 = 0.f;
    float x2 = 0.f;
    float y2 = 0.f;
    bool dual = false;
};

class Trace {
  public:
    void clear() {
        m_samples.clear();
    }

    void add(Sample const& sample) {
        if (m_samples.empty() || m_samples.back().frame < sample.frame) {
            m_samples.push_back(sample);
            return;
        }

        auto it = std::lower_bound(
            m_samples.begin(), m_samples.end(), sample.frame, [](Sample const& s, int64_t f) {
                return s.frame < f;
            });

        if (it != m_samples.end() && it->frame == sample.frame)
            *it = sample;
        else
            m_samples.insert(it, sample);
    }

    bool find(int64_t frame, Sample& out) const {
        auto it = std::lower_bound(
            m_samples.begin(), m_samples.end(), frame, [](Sample const& s, int64_t f) {
                return s.frame < f;
            });
        if (it == m_samples.end() || it->frame != frame)
            return false;

        out = *it;
        return true;
    }

    bool empty() const {
        return m_samples.empty();
    }

    size_t size() const {
        return m_samples.size();
    }

    int64_t firstFrame() const {
        return m_samples.empty() ? 0 : m_samples.front().frame;
    }

    int64_t lastFrame() const {
        return m_samples.empty() ? 0 : m_samples.back().frame;
    }

    std::vector<Sample> const& samples() const {
        return m_samples;
    }

  private:
    std::vector<Sample> m_samples;
};

template <class Fx>
Trace traceFromFixes(std::vector<Fx> const& fixes) {
    Trace trace;
    for (auto const& fix : fixes) {
        Sample sample;
        sample.frame = fix.frame;
        sample.x1 = fix.p1.pos.x;
        sample.y1 = fix.p1.pos.y;
        sample.x2 = fix.p2.pos.x;
        sample.y2 = fix.p2.pos.y;
        trace.add(sample);
    }
    return trace;
}

inline double tolerance(double framerate) {
    if (!validFramerate(framerate))
        framerate = 240.0;

    return std::max(0.05, kBaseTolerance * 240.0 / framerate);
}

inline double sampleError(Sample const& actual, Sample const& recorded) {
    double dx = static_cast<double>(actual.x1) - recorded.x1;
    double dy = static_cast<double>(actual.y1) - recorded.y1;
    double error = std::sqrt(dx * dx + dy * dy);

    if (actual.dual) {
        double dx2 = static_cast<double>(actual.x2) - recorded.x2;
        double dy2 = static_cast<double>(actual.y2) - recorded.y2;
        error = std::max(error, std::sqrt(dx2 * dx2 + dy2 * dy2));
    }

    return error;
}

struct ShiftState {
    int shift = 0;
    bool alive = true;
    int streak = 0;
    uint64_t agree = 0;
    int64_t lastGood = -1;
    int64_t failFrame = -1;
};

struct Alignment {
    bool valid = false;
    int shift = 0;
    uint64_t agree = 0;
    int64_t lastGood = -1;
    int64_t failFrame = -1;
    bool alive = false;
};

class AlignmentMonitor {
  public:
    void start(Trace const* recorded, double framerate, int window = kFixShiftWindow) {
        m_recorded = recorded;
        m_tolerance = tolerance(framerate);
        m_states.clear();
        m_observed = 0;
        m_lastObservedFrame = -1;

        for (int shift = -window; shift <= window; ++shift) {
            ShiftState state;
            state.shift = shift;
            m_states.push_back(state);
        }
    }

    void observe(Sample const& actual) {
        if (!m_recorded || actual.frame <= m_lastObservedFrame)
            return;

        m_lastObservedFrame = actual.frame;
        ++m_observed;

        for (auto& state : m_states) {
            if (!state.alive)
                continue;

            Sample recorded;
            if (!m_recorded->find(actual.frame - state.shift, recorded))
                continue;

            if (sampleError(actual, recorded) <= m_tolerance) {
                state.streak = 0;
                ++state.agree;
                state.lastGood = actual.frame;
                continue;
            }

            if (state.streak == 0)
                state.failFrame = actual.frame;

            if (++state.streak >= kSustain)
                state.alive = false;
        }
    }

    size_t aliveCount() const {
        size_t count = 0;
        for (auto const& state : m_states)
            count += state.alive ? 1 : 0;
        return count;
    }

    bool allDead() const {
        return !m_states.empty() && aliveCount() == 0;
    }

    uint64_t observed() const {
        return m_observed;
    }

    Alignment best() const {
        Alignment out;
        ShiftState const* winner = nullptr;

        for (auto const& state : m_states) {
            if (state.agree < kMinAgree)
                continue;

            if (!winner || better(state, *winner))
                winner = &state;
        }

        if (!winner)
            return out;

        out.valid = true;
        out.shift = winner->shift;
        out.agree = winner->agree;
        out.lastGood = winner->lastGood;
        out.failFrame = winner->alive ? -1 : winner->failFrame;
        out.alive = winner->alive;
        return out;
    }

  private:
    static bool better(ShiftState const& a, ShiftState const& b) {
        if (a.alive != b.alive)
            return a.alive;

        if (a.lastGood != b.lastGood)
            return a.lastGood > b.lastGood;

        if (a.agree != b.agree)
            return a.agree > b.agree;

        return std::abs(a.shift) < std::abs(b.shift);
    }

    Trace const* m_recorded = nullptr;
    double m_tolerance = kBaseTolerance;
    std::vector<ShiftState> m_states;
    uint64_t m_observed = 0;
    int64_t m_lastObservedFrame = -1;
};

inline uint64_t graceFrames(double framerate) {
    if (!validFramerate(framerate))
        framerate = 240.0;

    return static_cast<uint64_t>(std::max(1.0, std::round(framerate * kGraceSeconds)));
}

enum class Signal { Running, Reached, Died, Exhausted };

struct Observation {
    Signal signal = Signal::Running;
    uint64_t frame = 0;
};

class TrialWatch {
  public:
    void start(uint64_t lastInputFrame, uint64_t grace) {
        *this = TrialWatch();
        m_lastInputFrame = lastInputFrame;
        m_grace = grace;
        m_active = true;
    }

    bool active() const {
        return m_active;
    }

    uint64_t peak() const {
        return m_peak;
    }

    Observation observe(uint64_t frame, bool completed, bool inputsConsumed) {
        if (!m_active)
            return {Signal::Running, frame};

        if (completed) {
            m_active = false;
            return {Signal::Reached, frame};
        }

        if (frame < m_peak && m_peak - frame > kRewindTolerance) {
            m_active = false;
            return {Signal::Died, m_peak};
        }

        m_peak = std::max(m_peak, frame);

        if (inputsConsumed && frame >= m_lastInputFrame) {
            if (!m_consumed) {
                m_consumed = true;
                m_consumedAt = frame;
            }

            if (frame >= m_consumedAt && frame - m_consumedAt >= m_grace) {
                m_active = false;
                return {Signal::Exhausted, frame};
            }
        }

        return {Signal::Running, frame};
    }

  private:
    bool m_active = false;
    bool m_consumed = false;
    uint64_t m_lastInputFrame = 0;
    uint64_t m_grace = 0;
    uint64_t m_consumedAt = 0;
    uint64_t m_peak = 0;
};

struct Edit {
    size_t index = 0;
    int delta = 0;
};

struct Candidate {
    int inputShift = 0;
    int fixShift = 0;
    std::vector<Edit> edits;
    bool withFixes = false;
    bool abortOnDivergence = false;
};

struct Outcome {
    bool reachedEnd = false;
    bool inconclusive = false;
    uint64_t progress = 0;
    bool traced = false;
    int alignShift = 0;
    uint64_t alignAgree = 0;
};

struct Decision {
    bool tested = false;
    bool verified = false;
    bool changed = false;
    bool improved = false;
    bool pure = false;
    bool baselineOk = false;
    bool baselineInconclusive = false;
    int inputShift = 0;
    int fixShift = 0;
    std::vector<Edit> edits;
    uint64_t baselineProgress = 0;
    uint64_t finalProgress = 0;
    size_t trials = 0;
    size_t inconclusiveTrials = 0;
};

inline std::vector<int> globalOrder(int hint) {
    std::vector<int> order;
    for (int shift = -kMaxInputShift; shift <= kMaxInputShift; ++shift) {
        if (shift != 0)
            order.push_back(shift);
    }

    std::stable_sort(order.begin(), order.end(), [hint](int a, int b) {
        int da = std::abs(a - hint);
        int db = std::abs(b - hint);
        if (da != db)
            return da < db;
        if (std::abs(a) != std::abs(b))
            return std::abs(a) < std::abs(b);
        return a < b;
    });

    return order;
}

template <class In>
std::vector<In> applyCandidate(std::vector<In> const& base, Candidate const& candidate) {
    auto out = base;

    for (auto const& edit : candidate.edits) {
        if (edit.index >= out.size())
            continue;

        using Frame = decltype(out[edit.index].frame);
        size_t clamped = 0;
        auto maximum = std::min<uint64_t>(std::numeric_limits<Frame>::max(),
                                          std::numeric_limits<int>::max());
        out[edit.index].frame = shiftedFrame(out[edit.index].frame, edit.delta,
                                             out[edit.index].frame > 0 ? 1 : 0, maximum, clamped);
    }

    shiftInputs(out, candidate.inputShift);

    std::stable_sort(out.begin(), out.end(), [](In const& a, In const& b) {
        return a.frame < b.frame;
    });

    return out;
}

template <class Fx>
std::vector<Fx> applyFixShift(std::vector<Fx> const& fixes, Candidate const& candidate) {
    auto out = fixes;
    shiftFixes(out, candidate.fixShift);
    return out;
}

template <class In>
class Planner {
  public:
    struct Options {
        bool traced = false;
        bool hasFixes = false;
        double framerate = 240.0;
        size_t maxTrials = 90;
        size_t maxLocalRounds = 6;
        size_t localQueueLimit = 36;
    };

    Planner(std::vector<In> base, Options options) : m_base(std::move(base)), m_options(options) {
        if (!validFramerate(m_options.framerate))
            m_options.framerate = 240.0;

        m_minGain = std::max<uint64_t>(4, static_cast<uint64_t>(m_options.framerate * 0.025));
        m_bigGain = std::max<uint64_t>(30, static_cast<uint64_t>(m_options.framerate * 0.5));
        m_localWindow = static_cast<int64_t>(
            std::max(60.0, std::round(m_options.framerate * (m_options.traced ? 0.4 : 0.7))));
        m_margin = static_cast<uint64_t>(std::max(1.0, std::round(m_options.framerate * 0.1)));
    }

    bool done() const {
        return m_stage == Stage::Done;
    }

    size_t trials() const {
        return m_trials;
    }

    std::string stageName() const {
        switch (m_stage) {
            case Stage::Baseline:
                return "baseline";
            case Stage::Global:
                return "timing";
            case Stage::Local:
                return "local";
            case Stage::Verify:
                return "verify";
            default:
                return "done";
        }
    }

    bool next(Candidate& out) {
        while (!m_pending && m_stage != Stage::Done) {
            if (m_base.empty()) {
                m_stage = Stage::Done;
                return false;
            }

            if (m_stage == Stage::Global && m_globalIndex >= m_order.size()) {
                finishGlobal();
                continue;
            }

            if (m_stage == Stage::Local && m_localIndex >= m_localQueue.size()) {
                finishLocalBatch();
                continue;
            }

            switch (m_stage) {
                case Stage::Baseline:
                    out = makeCandidate(0, 0, {}, false);
                    break;
                case Stage::Global:
                    out = globalCandidate(m_order[m_globalIndex]);
                    break;
                case Stage::Local:
                    out = localCandidate(m_localQueue[m_localIndex]);
                    break;
                case Stage::Verify:
                    out = verifyCandidate();
                    break;
                default:
                    return false;
            }

            m_pending = true;
            return true;
        }

        return false;
    }

    void report(Outcome const& outcome) {
        if (!m_pending)
            return;

        m_pending = false;
        ++m_trials;
        if (outcome.inconclusive)
            ++m_inconclusiveTrials;

        switch (m_stage) {
            case Stage::Baseline:
                onBaseline(outcome);
                break;
            case Stage::Global:
                onGlobal(outcome);
                break;
            case Stage::Local:
                onLocal(outcome);
                break;
            case Stage::Verify:
                onVerify(outcome);
                break;
            default:
                break;
        }

        if ((m_stage == Stage::Global || m_stage == Stage::Local) &&
            m_trials >= m_options.maxTrials)
            beginVerifyOrFinish();
    }

    Decision decision() const {
        Decision d;
        d.tested = m_trials > 0;
        d.trials = m_trials;
        d.inconclusiveTrials = m_inconclusiveTrials;
        d.baselineOk = m_baseline.reachedEnd && m_baselineFixShift == 0;
        d.baselineInconclusive = m_baseline.inconclusive;
        d.baselineProgress = m_baseline.progress;
        d.inputShift = m_best.inputShift;
        d.fixShift = m_best.fixShift;
        d.edits = m_best.edits;
        d.finalProgress = m_best.outcome.progress;
        d.pure = m_options.traced && m_best.outcome.reachedEnd;
        d.verified = m_verified;
        d.changed = m_best.inputShift != 0 || m_best.fixShift != 0 || !m_best.edits.empty();
        d.improved = !d.verified && d.changed &&
                     m_best.outcome.progress > m_baseline.progress + m_margin;
        return d;
    }

  private:
    enum class Stage { Baseline, Global, Local, Verify, Done };

    struct Best {
        int inputShift = 0;
        int fixShift = 0;
        std::vector<Edit> edits;
        Outcome outcome;
    };

    struct LocalBest {
        Edit edit;
        Outcome outcome;
    };

    static constexpr size_t kCoreShiftCount = 9;
    static constexpr uint64_t kGradientMargin = 12;

    Candidate makeCandidate(int inputShift,
                            int fixShift,
                            std::vector<Edit> edits,
                            bool abortOnDivergence) const {
        Candidate c;
        c.inputShift = inputShift;
        c.fixShift = fixShift;
        c.edits = std::move(edits);
        c.withFixes = !m_options.traced && m_options.hasFixes;
        c.abortOnDivergence = abortOnDivergence && m_options.traced;
        return c;
    }

    Candidate globalCandidate(int shift) const {
        int fixShift = !m_options.hasFixes ? 0 : (m_options.traced ? m_baselineFixShift : shift);
        return makeCandidate(shift, fixShift, {}, true);
    }

    Candidate localCandidate(Edit const& edit) const {
        auto edits = mergedEdits(m_best.edits, edit);
        return makeCandidate(m_best.inputShift, m_best.fixShift, std::move(edits), true);
    }

    Candidate verifyCandidate() const {
        Candidate c = makeCandidate(m_best.inputShift, m_best.fixShift, m_best.edits, false);
        c.withFixes = m_options.hasFixes;
        return c;
    }

    static std::vector<Edit> mergedEdits(std::vector<Edit> edits, Edit const& edit) {
        for (auto& existing : edits) {
            if (existing.index == edit.index) {
                existing.delta += edit.delta;
                return edits;
            }
        }
        edits.push_back(edit);
        return edits;
    }

    static bool better(Outcome const& a, Outcome const& b) {
        if (a.reachedEnd != b.reachedEnd)
            return a.reachedEnd;
        return a.progress > b.progress;
    }

    void onBaseline(Outcome const& outcome) {
        m_baseline = outcome;
        if (outcome.inconclusive) {
            m_best.outcome = outcome;
            m_stage = Stage::Done;
            return;
        }
        bool reliable = outcome.traced && outcome.alignAgree >= kReliableAgree;
        m_baselineFixShift = reliable ? outcome.alignShift : 0;

        m_best = {};
        m_best.fixShift = m_options.traced ? m_baselineFixShift : 0;
        m_best.outcome = outcome;

        if (outcome.reachedEnd) {
            if (m_options.traced && m_baselineFixShift != 0 && m_options.hasFixes) {
                m_stage = Stage::Verify;
                return;
            }

            m_verified = true;
            m_stage = Stage::Done;
            return;
        }

        bool hinted = m_options.traced && outcome.traced && outcome.alignAgree >= kMinAgree;
        m_hintApplied = hinted;
        m_order = globalOrder(hinted ? outcome.alignShift : 0);

        if (!m_options.traced) {
            std::stable_sort(m_order.begin(), m_order.end(), [](int a, int b) {
                return std::abs(a) == 2 && std::abs(b) != 2;
            });
        }

        m_globalIndex = 0;
        m_stage = Stage::Global;
    }

    void onGlobal(Outcome const& outcome) {
        int shift = m_order[m_globalIndex];
        ++m_globalIndex;

        if (outcome.inconclusive)
            return;

        m_gradientSeen = m_gradientSeen || outcome.progress > m_baseline.progress + kGradientMargin;

        if (m_options.traced && !m_hintApplied && outcome.traced &&
            outcome.alignAgree >= kMinAgree) {
            m_hintApplied = true;
            reorderRemaining(outcome.alignShift);
        }

        if (better(outcome, m_best.outcome)) {
            m_best.inputShift = shift;
            if (m_options.traced)
                m_best.fixShift =
                    outcome.alignAgree >= kMinAgree ? outcome.alignShift : m_baselineFixShift;
            else
                m_best.fixShift = m_options.hasFixes ? shift : 0;
            m_best.edits.clear();
            m_best.outcome = outcome;
        }

        if (outcome.reachedEnd) {
            finishGlobal();
            return;
        }

        if (!m_options.traced && m_globalIndex == kCoreShiftCount && !m_gradientSeen)
            finishGlobal();
    }

    void reorderRemaining(int hint) {
        if (m_globalIndex >= m_order.size())
            return;

        std::stable_sort(m_order.begin() + static_cast<std::ptrdiff_t>(m_globalIndex),
                         m_order.end(),
                         [hint](int a, int b) {
                             int da = std::abs(a - hint);
                             int db = std::abs(b - hint);
                             if (da != db)
                                 return da < db;
                             return std::abs(a) < std::abs(b);
                         });
    }

    void finishGlobal() {
        m_globalIndex = m_order.size();

        if (m_best.outcome.reachedEnd) {
            beginVerifyOrFinish();
            return;
        }

        beginLocal();
    }

    void beginLocal() {
        m_round = 0;
        if (m_trials >= m_options.maxTrials || m_options.maxLocalRounds == 0) {
            beginVerifyOrFinish();
            return;
        }

        buildLocalQueue();
        if (m_localQueue.empty()) {
            beginVerifyOrFinish();
            return;
        }

        m_stage = Stage::Local;
    }

    void buildLocalQueue() {
        m_localQueue.clear();
        m_localIndex = 0;
        m_localBestGain = 0;
        m_haveLocalBest = false;

        std::vector<int64_t> working(m_base.size());
        for (size_t i = 0; i < m_base.size(); ++i) {
            int64_t frame = static_cast<int64_t>(m_base[i].frame);
            for (auto const& edit : m_best.edits) {
                if (edit.index == i)
                    frame += edit.delta;
            }
            working[i] = frame + m_best.inputShift;
        }

        int64_t progress = static_cast<int64_t>(m_best.outcome.progress);
        std::vector<size_t> indices;
        for (size_t i = 0; i < m_base.size(); ++i) {
            if (working[i] <= progress + 2 && working[i] >= progress - m_localWindow)
                indices.push_back(i);
        }

        std::sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
            if (working[a] != working[b])
                return working[a] > working[b];
            return a > b;
        });

        static constexpr int deltas[] = {-1, 1, -2, 2, -3, 3};

        for (int delta : deltas) {
            for (size_t index : indices) {
                if (m_localQueue.size() >= m_options.localQueueLimit)
                    return;

                int64_t target = working[index] + delta;
                if (target < 1)
                    continue;

                if (!respectsNeighbors(working, index, target))
                    continue;

                m_localQueue.push_back({index, delta});
            }
        }
    }

    bool respectsNeighbors(std::vector<int64_t> const& working, size_t index, int64_t target) const {
        for (size_t i = index; i-- > 0;) {
            if (sameChannel(m_base[i], m_base[index])) {
                if (target < working[i])
                    return false;
                break;
            }
        }

        for (size_t i = index + 1; i < m_base.size(); ++i) {
            if (sameChannel(m_base[i], m_base[index])) {
                if (target > working[i])
                    return false;
                break;
            }
        }

        return true;
    }

    static bool sameChannel(In const& a, In const& b) {
        return a.button == b.button && a.player2 == b.player2;
    }

    void onLocal(Outcome const& outcome) {
        Edit edit = m_localQueue[m_localIndex];
        ++m_localIndex;

        if (outcome.inconclusive) {
            if (m_localIndex >= m_localQueue.size())
                finishLocalBatch();
            return;
        }

        uint64_t gain = outcome.progress > m_best.outcome.progress
                            ? outcome.progress - m_best.outcome.progress
                            : 0;

        if (outcome.reachedEnd || gain >= m_bigGain) {
            m_localBest = {edit, outcome};
            m_haveLocalBest = true;
            applyLocalBest();
            return;
        }

        if (gain >= m_minGain && (!m_haveLocalBest || gain > m_localBestGain)) {
            m_localBest = {edit, outcome};
            m_localBestGain = gain;
            m_haveLocalBest = true;
        }

        if (m_localIndex >= m_localQueue.size())
            finishLocalBatch();
    }

    void applyLocalBest() {
        m_best.edits = mergedEdits(m_best.edits, m_localBest.edit);
        m_best.outcome = m_localBest.outcome;
        m_haveLocalBest = false;
        ++m_round;

        if (m_best.outcome.reachedEnd || m_round >= m_options.maxLocalRounds ||
            m_trials >= m_options.maxTrials) {
            beginVerifyOrFinish();
            return;
        }

        buildLocalQueue();
        if (m_localQueue.empty())
            beginVerifyOrFinish();
    }

    void finishLocalBatch() {
        if (m_haveLocalBest) {
            applyLocalBest();
            return;
        }

        beginVerifyOrFinish();
    }

    void beginVerifyOrFinish() {
        if (m_options.traced && m_options.hasFixes) {
            m_stage = Stage::Verify;
            return;
        }

        m_verified = m_best.outcome.reachedEnd;
        m_stage = Stage::Done;
    }

    void onVerify(Outcome const& outcome) {
        m_verified = outcome.reachedEnd;
        m_stage = Stage::Done;
    }

    std::vector<In> m_base;
    Options m_options;
    Stage m_stage = Stage::Baseline;
    bool m_pending = false;
    size_t m_trials = 0;
    size_t m_inconclusiveTrials = 0;

    Outcome m_baseline;
    int m_baselineFixShift = 0;
    Best m_best;
    bool m_verified = false;

    std::vector<int> m_order;
    size_t m_globalIndex = 0;
    bool m_gradientSeen = false;
    bool m_hintApplied = false;

    std::vector<Edit> m_localQueue;
    size_t m_localIndex = 0;
    LocalBest m_localBest;
    uint64_t m_localBestGain = 0;
    bool m_haveLocalBest = false;
    size_t m_round = 0;

    uint64_t m_minGain = 4;
    uint64_t m_bigGain = 120;
    uint64_t m_margin = 24;
    int64_t m_localWindow = 96;
};

}
