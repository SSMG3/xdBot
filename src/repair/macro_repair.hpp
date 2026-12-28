#pragma once

#include <utility>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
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
    // Releases with nothing held. xdBot 2.x recorded one whenever a practice checkpoint was loaded.
    std::vector<uint64_t> strayReleaseFrames;

    size_t changes() const {
        return outOfOrderInputs + invalidButtons + invalidFrames + duplicateInputs + orphanReleases +
               outOfOrderFixes + duplicateFixes + invalidFixes + (badFramerate ? 1 : 0);
    }

    bool clean() const {
        return changes() == 0;
    }
};

template <class In>
void repairInputs(std::vector<In>& inputs, Report& report, bool keepStrayReleases = false) {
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
                if (sameFrame) {
                    ++report.duplicateInputs;
                    continue;
                }
                report.strayReleaseFrames.push_back(static_cast<uint64_t>(input.frame));
                if (!keepStrayReleases) {
                    ++report.orphanReleases;
                    continue;
                }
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

template <class In>
size_t dropStrayReleases(std::vector<In>& inputs) {
    Report report;
    repairInputs(inputs, report);
    return report.orphanReleases;
}

inline constexpr uint64_t kHashSeed = 1469598103934665603ull;

inline void mixHash(uint64_t& hash, uint64_t value) {
    hash = (hash ^ value) * 1099511628211ull;
}

template <class In>
uint64_t inputHash(std::vector<In> const& inputs) {
    uint64_t hash = kHashSeed;
    for (auto const& input : inputs) {
        mixHash(hash, static_cast<uint64_t>(input.frame));
        mixHash(hash,
                static_cast<uint64_t>(static_cast<int>(input.button)) * 4 +
                    (input.player2 ? 2 : 0) + (input.down ? 1 : 0));
    }
    return hash;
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
Report repair(std::vector<In>& inputs,
              std::vector<Fx>& fixes,
              double& framerate,
              bool keepStrayReleases = false) {
    Report report;

    if (!validFramerate(framerate)) {
        framerate = 240.0;
        report.badFramerate = true;
    }

    repairInputs(inputs, report, keepStrayReleases);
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
    bool tail = false;  // also moves every later input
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

// Total frame offset the edits give each input.
inline std::vector<int> editOffsets(size_t count, std::vector<Edit> const& edits) {
    std::vector<int> offsets(count, 0);
    std::vector<int> tails(count, 0);
    for (auto const& edit : edits) {
        if (edit.index < count)
            (edit.tail ? tails : offsets)[edit.index] += edit.delta;
    }

    int running = 0;
    for (size_t i = 0; i < count; ++i) {
        running += tails[i];
        offsets[i] += running;
    }
    return offsets;
}

template <class In>
std::vector<In> applyCandidate(std::vector<In> const& base, Candidate const& candidate) {
    auto out = base;
    auto offsets = editOffsets(out.size(), candidate.edits);
    size_t clamped = 0;

    for (size_t i = 0; i < out.size(); ++i) {
        if (offsets[i] == 0)
            continue;

        using Frame = decltype(out[i].frame);
        auto maximum = std::min<uint64_t>(std::numeric_limits<Frame>::max(),
                                          std::numeric_limits<int>::max());
        out[i].frame = shiftedFrame(
            out[i].frame, offsets[i], out[i].frame > 0 ? 1 : 0, maximum, clamped);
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

// Searches for the timing changes that let a macro play through again.
//
// It first tries moving the whole macro, then works forward from each point of failure by
// moving the inputs around it. Results that get further are explored first, and dead ends are
// backed out of so that one misleading change does not stop the search.
template <class In>
class Planner {
  public:
    struct Options {
        bool traced = false;
        bool hasFixes = false;
        double framerate = 240.0;
        size_t maxTrials = 1500;
        size_t stallTrials = 200;
        size_t maxLocalRounds = 400;
        size_t localQueueLimit = 72;
        // Frames where the recording picked up again after a practice checkpoint.
        std::vector<uint64_t> boundaries;
        // The best result of an earlier, interrupted search over the same macro.
        std::optional<Candidate> resume;
    };

    Planner(std::vector<In> base, Options options)
        : m_base(std::move(base)), m_options(std::move(options)) {
        if (!validFramerate(m_options.framerate))
            m_options.framerate = 240.0;

        double fps = m_options.framerate;
        m_minGain = std::max<uint64_t>(4, static_cast<uint64_t>(fps * 0.025));
        m_bigGain = std::max<uint64_t>(30, static_cast<uint64_t>(fps * 0.25));
        m_nearWindow = static_cast<int64_t>(
            std::max(60.0, std::round(fps * (m_options.traced ? 0.35 : 0.5))));
        m_farWindow = static_cast<int64_t>(std::max(240.0, std::round(fps * 2.5)));
        m_margin = static_cast<uint64_t>(std::max(1.0, std::round(fps * 0.1)));
        indexInputs();
    }

    bool done() const {
        return m_stage == Stage::Done;
    }

    size_t trials() const {
        return m_trials;
    }

    uint64_t bestProgress() const {
        return m_best.outcome.progress;
    }

    bool hasImproved() const {
        return changed(m_best) && m_best.outcome.progress > m_baseline.progress + m_margin;
    }

    Candidate bestCandidate() const {
        Candidate c;
        c.inputShift = m_best.inputShift;
        c.fixShift = m_best.fixShift;
        c.edits = m_best.edits;
        return c;
    }

    std::string stageName() const {
        switch (m_stage) {
            case Stage::Baseline:
                return "baseline";
            case Stage::Resume:
                return "resume";
            case Stage::Global:
                return "timing";
            case Stage::Search:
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

            switch (m_stage) {
                case Stage::Baseline:
                    out = makeCandidate(0, 0, {}, false);
                    remember(out);
                    break;
                case Stage::Resume:
                    out = makeCandidate(m_options.resume->inputShift,
                                        m_options.resume->fixShift,
                                        m_options.resume->edits,
                                        true);
                    remember(out);
                    break;
                case Stage::Global:
                    if (m_globalIndex >= m_order.size()) {
                        startSearch();
                        continue;
                    }
                    out = globalCandidate(m_order[m_globalIndex]);
                    remember(out);
                    break;
                case Stage::Search:
                    if (!nextSearch(out)) {
                        beginVerifyOrFinish();
                        continue;
                    }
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
            case Stage::Resume:
                onResume(outcome);
                break;
            case Stage::Global:
                onGlobal(outcome);
                break;
            case Stage::Search:
                onSearch(outcome);
                break;
            case Stage::Verify:
                onVerify(outcome);
                break;
            default:
                break;
        }

        bool outOfBudget = m_trials >= m_options.maxTrials;
        bool stalled = m_stage == Stage::Search && m_trials - m_lastGain >= m_options.stallTrials;
        if ((m_stage == Stage::Resume || m_stage == Stage::Global || m_stage == Stage::Search) &&
            (outOfBudget || stalled))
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
        d.changed = changed(m_best);
        d.improved = !d.verified && hasImproved();
        return d;
    }

  private:
    enum class Stage { Baseline, Resume, Global, Search, Verify, Done };

    // One set of changes and how far it got.
    struct Progress {
        int inputShift = 0;
        int fixShift = 0;
        std::vector<Edit> edits;
        Outcome outcome;
    };

    using Change = std::vector<Edit>;

    struct Node {
        Progress state;
        size_t depth = 0;
        bool built = false;
        std::vector<std::vector<Change>> sections;
        size_t section = 0;
        size_t next = 0;
        std::vector<Progress> found;  // changes that got further, best last
    };

    static constexpr size_t kCoreShiftCount = 9;
    static constexpr uint64_t kGradientMargin = 12;
    static constexpr size_t kFoundLimit = 3;

    static bool changed(Progress const& p) {
        return p.inputShift != 0 || p.fixShift != 0 || !p.edits.empty();
    }

    static bool better(Outcome const& a, Outcome const& b) {
        if (a.reachedEnd != b.reachedEnd)
            return a.reachedEnd;
        return a.progress > b.progress;
    }

    static size_t channel(In const& input) {
        return (static_cast<size_t>(input.button) % (kMaxButton + 1)) * 2 + (input.player2 ? 1 : 0);
    }

    void indexInputs() {
        size_t count = m_base.size();
        m_previous.assign(count, count);
        m_following.assign(count, count);
        m_inert.assign(count, false);

        constexpr size_t channels = (kMaxButton + 1) * 2;
        size_t last[channels];
        bool held[channels] = {};
        std::fill(std::begin(last), std::end(last), count);

        for (size_t i = 0; i < count; ++i) {
            size_t c = channel(m_base[i]);
            if (last[c] < count) {
                m_previous[i] = last[c];
                m_following[last[c]] = i;
            }
            last[c] = i;
            // Releasing a button that is not held does nothing, so moving it cannot help.
            m_inert[i] = !m_base[i].down && !held[c];
            held[c] = m_base[i].down;
        }

        for (uint64_t boundary : m_options.boundaries) {
            auto it = std::lower_bound(
                m_base.begin(), m_base.end(), boundary, [](In const& input, uint64_t frame) {
                    return static_cast<uint64_t>(input.frame) < frame;
                });
            if (it != m_base.end())
                m_restarts.push_back(static_cast<size_t>(it - m_base.begin()));
        }
        std::sort(m_restarts.begin(), m_restarts.end());
        m_restarts.erase(std::unique(m_restarts.begin(), m_restarts.end()), m_restarts.end());
    }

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

    Candidate verifyCandidate() const {
        Candidate c = makeCandidate(m_best.inputShift, m_best.fixShift, m_best.edits, false);
        c.withFixes = m_options.hasFixes;
        return c;
    }

    // Returns false if a candidate that plays back identically was already tried.
    bool remember(Candidate const& candidate) {
        uint64_t hash = inputHash(applyCandidate(m_base, candidate));
        mixHash(hash, static_cast<uint64_t>(static_cast<int64_t>(candidate.fixShift)));
        return m_tried.insert(hash).second;
    }

    void consider(Progress const& progress) {
        if (!better(progress.outcome, m_best.outcome))
            return;

        if (progress.outcome.reachedEnd ||
            progress.outcome.progress >= m_best.outcome.progress + m_minGain)
            m_lastGain = m_trials;
        m_best = progress;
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

        m_root = m_best;

        bool hinted = m_options.traced && outcome.traced && outcome.alignAgree >= kMinAgree;
        m_hintApplied = hinted;
        m_order = globalOrder(hinted ? outcome.alignShift : 0);

        if (!m_options.traced) {
            std::stable_sort(m_order.begin(), m_order.end(), [](int a, int b) {
                return std::abs(a) == 2 && std::abs(b) != 2;
            });
        }

        m_globalIndex = 0;
        m_stage = m_options.resume ? Stage::Resume : Stage::Global;
    }

    void onResume(Outcome const& outcome) {
        m_stage = Stage::Global;
        if (outcome.inconclusive)
            return;

        Progress resumed{m_options.resume->inputShift,
                         m_options.resume->fixShift,
                         m_options.resume->edits,
                         outcome};
        consider(resumed);

        if (outcome.reachedEnd) {
            beginVerifyOrFinish();
            return;
        }

        if (outcome.progress >= m_baseline.progress + m_minGain) {
            m_resumed = std::move(resumed);
            startSearch();
        }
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

        Progress trial;
        trial.inputShift = shift;
        if (m_options.traced)
            trial.fixShift =
                outcome.alignAgree >= kMinAgree ? outcome.alignShift : m_baselineFixShift;
        else
            trial.fixShift = m_options.hasFixes ? shift : 0;
        trial.outcome = outcome;

        if (!m_global || better(outcome, m_global->outcome))
            m_global = trial;
        consider(trial);

        if (outcome.reachedEnd) {
            beginVerifyOrFinish();
            return;
        }

        if (!m_options.traced && m_globalIndex == kCoreShiftCount && !m_gradientSeen)
            startSearch();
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

    void push(Progress state, size_t depth) {
        Node node;
        node.state = std::move(state);
        node.depth = depth;
        m_stack.push_back(std::move(node));
    }

    void startSearch() {
        if (m_options.maxLocalRounds == 0 || m_trials >= m_options.maxTrials) {
            beginVerifyOrFinish();
            return;
        }

        m_stack.clear();
        if (m_resumed) {
            push(m_root, 0);
            push(*m_resumed, 0);
        } else if (!m_global || m_global->outcome.progress < m_baseline.progress + m_minGain) {
            push(m_root, 0);
        } else if (m_global->outcome.progress >= m_baseline.progress + m_bigGain) {
            push(m_root, 0);
            push(*m_global, 0);
        } else {
            // A small gain from moving everything is more likely to be luck than a real offset.
            push(*m_global, 0);
            push(m_root, 0);
        }

        m_lastGain = m_trials;
        m_stage = Stage::Search;
    }

    bool nextSearch(Candidate& out) {
        while (!m_stack.empty()) {
            Node& node = m_stack.back();
            if (!node.built)
                build(node);

            if (node.section < node.sections.size() &&
                node.next < node.sections[node.section].size()) {
                auto edits = merged(node.state.edits, node.sections[node.section][node.next++]);
                out = makeCandidate(node.state.inputShift, node.state.fixShift, edits, true);
                if (!remember(out))
                    continue;
                m_trialEdits = std::move(edits);
                return true;
            }

            if (!node.found.empty()) {
                Progress child = std::move(node.found.back());
                node.found.pop_back();
                push(std::move(child), node.depth + 1);
                continue;
            }

            if (node.section + 1 < node.sections.size()) {
                ++node.section;
                node.next = 0;
                continue;
            }

            m_stack.pop_back();
        }
        return false;
    }

    void onSearch(Outcome const& outcome) {
        if (outcome.inconclusive || m_stack.empty())
            return;

        Node& node = m_stack.back();
        Progress trial{node.state.inputShift, node.state.fixShift, std::move(m_trialEdits), outcome};
        consider(trial);

        if (outcome.reachedEnd) {
            beginVerifyOrFinish();
            return;
        }

        if (node.depth >= m_options.maxLocalRounds ||
            outcome.progress < node.state.outcome.progress + m_minGain)
            return;

        if (outcome.progress >= node.state.outcome.progress + m_bigGain) {
            push(std::move(trial), node.depth + 1);
            return;
        }

        auto it = std::find_if(node.found.begin(), node.found.end(), [&](Progress const& p) {
            return p.outcome.progress >= outcome.progress;
        });
        node.found.insert(it, std::move(trial));
        if (node.found.size() > kFoundLimit)
            node.found.erase(node.found.begin());
    }

    static std::vector<Edit> merged(std::vector<Edit> edits, Change const& change) {
        for (auto const& edit : change) {
            auto it = std::find_if(edits.begin(), edits.end(), [&](Edit const& existing) {
                return existing.index == edit.index && existing.tail == edit.tail;
            });
            if (it == edits.end()) {
                edits.push_back(edit);
                continue;
            }
            it->delta += edit.delta;
            if (it->delta == 0)
                edits.erase(it);
        }
        return edits;
    }

    bool canMove(std::vector<int64_t> const& frames, size_t index, int delta) const {
        int64_t target = frames[index] + delta;
        if (target < 1)
            return false;
        size_t before = m_previous[index];
        size_t after = m_following[index];
        return (before >= m_base.size() || target >= frames[before]) &&
               (after >= m_base.size() || target <= frames[after]);
    }

    // Moving every input from `index` on must not push one past the input before it.
    bool canMoveTail(std::vector<int64_t> const& frames, size_t index, int delta) const {
        if (delta >= 0)
            return true;
        if (frames[index] + delta < 1)
            return false;

        bool seen[(kMaxButton + 1) * 2] = {};
        for (size_t i = index; i < m_base.size(); ++i) {
            size_t c = channel(m_base[i]);
            if (seen[c])
                continue;
            seen[c] = true;
            size_t before = m_previous[i];
            if (before < m_base.size() && frames[i] + delta < frames[before])
                return false;
        }
        return true;
    }

    // Moves a press together with its release, so the button is held for just as long.
    void addPair(std::vector<Change>& out,
                 std::vector<int64_t> const& frames,
                 size_t index,
                 int delta) const {
        size_t press = index;
        size_t release = index;
        if (m_base[index].down)
            release = m_following[index];
        else
            press = m_previous[index];

        if (press >= m_base.size() || release >= m_base.size() || !m_base[press].down ||
            m_base[release].down)
            return;

        size_t before = m_previous[press];
        size_t after = m_following[release];
        if (frames[press] + delta < 1 ||
            (before < m_base.size() && frames[press] + delta < frames[before]) ||
            (after < m_base.size() && frames[release] + delta > frames[after]))
            return;

        out.push_back({{press, delta, false}, {release, delta, false}});
    }

    void build(Node& node) const {
        node.built = true;

        size_t count = m_base.size();
        auto offsets = editOffsets(count, node.state.edits);
        std::vector<int64_t> frames(count);
        for (size_t i = 0; i < count; ++i) {
            int64_t frame = static_cast<int64_t>(m_base[i].frame);
            frames[i] = std::max<int64_t>(frame + offsets[i] + node.state.inputShift, 0);
        }

        int64_t failure = static_cast<int64_t>(node.state.outcome.progress);
        std::vector<size_t> near;
        std::vector<size_t> far;
        for (size_t i = 0; i < count; ++i) {
            if (m_inert[i] || frames[i] > failure + 2 || frames[i] < failure - m_farWindow)
                continue;
            (frames[i] >= failure - m_nearWindow ? near : far).push_back(i);
        }

        auto latestFirst = [&](size_t a, size_t b) {
            if (frames[a] != frames[b])
                return frames[a] > frames[b];
            return a > b;
        };
        std::sort(near.begin(), near.end(), latestFirst);
        std::sort(far.begin(), far.end(), latestFirst);
        std::vector<size_t> closest(near.begin(),
                                    near.begin() + static_cast<std::ptrdiff_t>(
                                                       std::min<size_t>(near.size(), 3)));

        std::vector<size_t> restarts;
        for (auto it = m_restarts.rbegin(); it != m_restarts.rend() && restarts.size() < 4; ++it) {
            if (frames[*it] > failure + 2)
                continue;
            if (!restarts.empty() && frames[*it] < failure - m_farWindow)
                break;
            restarts.push_back(*it);
        }

        auto singles = [&](std::vector<Change>& out, std::vector<size_t> const& indices, int delta) {
            for (size_t i : indices) {
                if (canMove(frames, i, delta))
                    out.push_back({{i, delta, false}});
            }
        };
        auto tails = [&](std::vector<Change>& out,
                         std::vector<size_t> const& indices,
                         int delta,
                         size_t limit) {
            for (size_t k = 0; k < indices.size() && k < limit; ++k) {
                if (canMoveTail(frames, indices[k], delta))
                    out.push_back({{indices[k], delta, true}});
            }
        };
        auto pairs = [&](std::vector<Change>& out, std::vector<size_t> const& indices, int delta) {
            for (size_t i : indices)
                addPair(out, frames, i, delta);
        };

        // The most likely fixes: the inputs right before the failure, and the point where the
        // recording last resumed from a checkpoint.
        std::vector<size_t> resumedInputs;
        if (!restarts.empty()) {
            for (size_t i = restarts.front(); i < count && resumedInputs.size() < 2; ++i) {
                if (m_base[i].down && frames[i] <= failure + 2)
                    resumedInputs.push_back(i);
            }
        }

        std::vector<Change> likely;
        for (int d : {-1, 1})
            tails(likely, restarts, d, 2);
        for (int d : {-1, 1})
            singles(likely, closest, d);
        for (int d : {-1, 1})
            singles(likely, resumedInputs, d);
        for (int d : {-2, 2})
            tails(likely, restarts, d, 1);
        for (int d : {-2, 2})
            singles(likely, closest, d);
        for (int d : {-1, 1})
            pairs(likely, closest, d);

        std::vector<Change> around;
        for (int d : {-1, 1, -2, 2})
            singles(around, near, d);
        for (int d : {-1, 1})
            tails(around, near, d, near.size());
        for (int d : {-3, 3})
            singles(around, closest, d);
        for (int d : {-2, 2})
            pairs(around, near, d);

        std::vector<Change> earlier;
        for (int d : {-1, 1})
            singles(earlier, far, d);
        for (int d : {-3, 3, -2, 2, -1, 1})
            tails(earlier, restarts, d, restarts.size());
        for (int d : {-1, 1})
            pairs(earlier, far, d);
        for (int d : {-4, 4, -5, 5})
            singles(earlier, closest, d);
        for (int d : {-3, 3})
            singles(earlier, near, d);

        for (auto* section : {&likely, &around, &earlier}) {
            if (section->size() > m_options.localQueueLimit)
                section->resize(m_options.localQueueLimit);
            node.sections.push_back(std::move(*section));
        }
    }

    void beginVerifyOrFinish() {
        m_stack.clear();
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
    size_t m_lastGain = 0;

    Outcome m_baseline;
    int m_baselineFixShift = 0;
    Progress m_root;
    Progress m_best;
    std::optional<Progress> m_global;
    std::optional<Progress> m_resumed;
    bool m_verified = false;

    std::vector<int> m_order;
    size_t m_globalIndex = 0;
    bool m_gradientSeen = false;
    bool m_hintApplied = false;

    std::vector<Node> m_stack;
    std::vector<Edit> m_trialEdits;
    std::unordered_set<uint64_t> m_tried;

    std::vector<size_t> m_previous;
    std::vector<size_t> m_following;
    std::vector<bool> m_inert;
    std::vector<size_t> m_restarts;

    uint64_t m_minGain = 6;
    uint64_t m_bigGain = 60;
    uint64_t m_margin = 24;
    int64_t m_nearWindow = 120;
    int64_t m_farWindow = 600;
};

}
