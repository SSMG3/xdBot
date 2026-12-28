#include "macro_repair_flow.hpp"
#include <algorithm>
#include <system_error>
#include <utility>
#include <vector>
#include "../utils/fs_compat.hpp"

#include "macro_repair.hpp"
#include "report_pages.hpp"
#include "../core/macro_conversion.hpp"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <Geode/modify/PlayLayer.hpp>

using namespace geode::prelude;

namespace macro_repair_flow {
namespace {

constexpr uint64_t kMinObservedBeforeAbort = 10;

enum class Phase { Waiting, Running };

struct SavedSettings {
    bool speedhackEnabled = false;
    bool stopPlaying = false;
    bool frameFixes = false;
    bool inputFixes = false;
    int frameOffset = 0;
};

struct Resume {
    uint64_t inputHash = 0;
    macro_repair::Candidate candidate;
};

struct Session {
    std::filesystem::path path;
    BotReplay original;
    BotReplay base;
    macro_repair::Report report;
    std::optional<macro_repair::Planner<ReplayInput>> planner;
    macro_repair::Trace recorded;
    macro_repair::AlignmentMonitor monitor;
    macro_repair::Candidate current;
    macro_repair::TrialWatch watch;
    macro_repair::VersionInfo version;
    macro_repair::FixStyle style = macro_repair::FixStyle::None;
    Phase phase = Phase::Waiting;
    bool traced = false;
    bool trialLive = false;
    bool pendingNext = false;
    bool finishing = false;
    bool settingsApplied = false;
    uint64_t lastInputFrame = 0;
    SavedSettings saved;
    geode::Ref<Notification> status;
};

std::optional<Session> g_session;
std::unordered_set<std::string> g_declined;
// Best result of a stopped check, so that checking the same macro again continues from it.
std::unordered_map<std::string, Resume> g_resume;

void begin(std::filesystem::path const& path);
void startTrial();
void conclude(bool tested, std::string const& skipReason);

std::string pathKey(std::filesystem::path const& path) {
    return xdfs::pathToString(path);
}

SaveFormat formatFor(std::filesystem::path const& path) {
    auto ext = path.extension();
    if (ext == ".gdr2")
        return SaveFormat::GDR2;
    if (ext == ".gdr")
        return SaveFormat::GDR1;
    if (ext == ".json")
        return SaveFormat::JSON;
    return SaveFormat::GDR2;
}

void notify(std::string const& text, NotificationIcon icon, float seconds = 1.5f) {
    Notification::create(text, icon, seconds)->show();
}

uint64_t percentOf(uint64_t frame, uint64_t total) {
    return total == 0 ? 0 : std::min<uint64_t>(100, frame * 100 / total);
}

void showStatus(Session& session) {
    auto text = fmt::format("Macro Repair: test {} ({}), best {}%",
                            session.planner->trials() + 1,
                            session.planner->stageName(),
                            percentOf(session.planner->bestProgress(), session.lastInputFrame));

    if (session.status) {
        session.status->setString(text);
        return;
    }

    // Stays up until the check ends. A new one per test would pile up in the queue.
    session.status = Notification::create(text, NotificationIcon::Loading, 0.f);
    session.status->show();
}

void hideStatus(Session& session) {
    if (session.status)
        session.status->cancel();
    session.status = nullptr;
}

void showReportPage(std::string const& title, std::shared_ptr<std::vector<std::string>> pages, size_t index) {
    auto heading = pages->size() == 1 ? title : title + fmt::format(" ({}/{})", index + 1, pages->size());
    if (index + 1 == pages->size()) {
        FLAlertLayer::create(nullptr, heading.c_str(), (*pages)[index], "OK", nullptr, 350.f)->show();
        return;
    }
    geode::createQuickPopup(heading, (*pages)[index], "Close", "Next",
        [title, pages, index](auto, bool next) {
            if (next)
                showReportPage(title, pages, index + 1);
        });
}

void alertBox(std::string const& title, std::string const& body) {
    auto pages = std::make_shared<std::vector<std::string>>(macro_repair::reportPages(body));
    showReportPage(title, pages, 0);
}

void applySettings(Session& session) {
    auto& bot = Bot::get();

    session.saved.speedhackEnabled = bot.speedhackEnabled;
    session.saved.stopPlaying = bot.stopPlaying;
    session.saved.frameFixes = bot.frameFixes;
    session.saved.inputFixes = bot.inputFixes;
    session.saved.frameOffset = bot.frameOffset;

    // The scheduler hook fast forwards the tests itself.
    bot.speedhackEnabled = false;
    bot.stopPlaying = false;
    bot.frameOffset = 0;
    bot.updater.resetStepState();
    Bot::updatePitch(1.f);

    session.settingsApplied = true;
}

void applyFixMode(Session const& session, bool withFixes) {
    auto& bot = Bot::get();
    bot.frameFixes = withFixes && session.style == macro_repair::FixStyle::Frame;
    bot.inputFixes = withFixes && session.style == macro_repair::FixStyle::Input;
}

void restoreSettings(Session& session) {
    if (!session.settingsApplied)
        return;

    auto& bot = Bot::get();
    bot.speedhackEnabled = session.saved.speedhackEnabled;
    bot.stopPlaying = session.saved.stopPlaying;
    bot.frameFixes = session.saved.frameFixes;
    bot.inputFixes = session.saved.inputFixes;
    bot.frameOffset = session.saved.frameOffset;
    bot.updater.resetStepState();

    session.settingsApplied = false;
}

std::string styleName(macro_repair::FixStyle style) {
    switch (style) {
        case macro_repair::FixStyle::Frame:
            return "Frame Fixes";
        case macro_repair::FixStyle::Input:
            return "Input Fixes";
        default:
            return "Vanilla";
    }
}

std::string testNote(Session const& session) {
    std::string note = fmt::format("Tested as a <cy>{}</c> macro.", styleName(session.style));

    if (session.saved.frameOffset != 0) {
        note += fmt::format(
            " Your Frame Offset setting is <cy>{}</c>. The test ran with it at 0, so set it back "
            "to 0 to play the repaired macro.",
            session.saved.frameOffset);
    }

    return note;
}

std::string describeCandidate(macro_repair::Candidate const& c) {
    std::string edits;
    for (auto const& edit : c.edits)
        edits += fmt::format(" {}{}{:+}", edit.index, edit.tail ? "+" : ":", edit.delta);

    return fmt::format("inputs {:+}, fixes {:+}, edits [{}], fixes {}",
                       c.inputShift,
                       c.fixShift,
                       edits.empty() ? edits : edits.substr(1),
                       c.withFixes ? "on" : "off");
}

std::string describeChange(macro_repair::Decision const& d, bool traced) {
    std::string out;

    if (d.inputShift != 0)
        out += fmt::format("Every input was moved by <cy>{:+}</c> frames.", d.inputShift);

    if (d.fixShift != 0 && (traced || d.inputShift != 0)) {
        if (!out.empty())
            out += " ";
        out += fmt::format("Every frame fix was moved by <cy>{:+}</c> frames.", d.fixShift);
    }

    auto tails = static_cast<size_t>(std::count_if(
        d.edits.begin(), d.edits.end(), [](macro_repair::Edit const& edit) { return edit.tail; }));
    auto nudges = d.edits.size() - tails;

    if (nudges > 0) {
        if (!out.empty())
            out += " ";
        out += fmt::format("Single inputs were nudged by a few frames (<cy>{}</c>).", nudges);
    }

    if (tails > 0) {
        if (!out.empty())
            out += " ";
        out += fmt::format("The timing of everything after certain points was shifted "
                           "(<cy>{}</c>).",
                           tails);
    }

    return out;
}

void loadIntoBot(BotReplay replay, bool restartPlayback) {
    auto& bot = Bot::get();
    bot.replay = std::move(replay);
    bot.replay.canChangeFPS = false;
    bot.replay.xdBotMacro = bot.replay.botInfo.name == "xdBot";
    bot.currentAction = 0;
    bot.currentFrameFix = 0;

    if (restartPlayback && bot.state == state::playing)
        bot.restart = true;

    Bot::updateMacroTPS();
}

std::optional<std::string> blocker(BotReplay const& replay) {
    auto& bot = Bot::get();
    auto* pl = PlayLayer::get();

    if (!pl)
        return std::string("No level is open. Open the level this macro was recorded on and load "
                           "the macro again from inside it to run the timing test.");

    if (replay.levelInfo.id != 0 &&
        static_cast<uint32_t>(pl->m_level->m_levelID.value()) != replay.levelInfo.id) {
        return fmt::format(
            "This macro was recorded on <cy>{}</c> (ID {}). Open that level and load the macro "
            "again to run the timing test.",
            replay.levelInfo.name,
            replay.levelInfo.id);
    }

    if (pl->m_levelEndAnimationStarted || pl->m_hasCompletedLevel)
        return std::string("The level has already been completed. Restart the level and load the "
                           "macro again to run the timing test.");

    if (pl->m_isPracticeMode)
        return std::string("Practice mode is on. Leave practice mode and load the macro again to "
                           "run the timing test.");

    if (bot.state == state::recording)
        return std::string("Recording is active. Stop recording and load the macro again to run "
                           "the timing test.");

    if (bot.frameStepper)
        return std::string("The frame stepper is on. Turn it off and load the macro again to run "
                           "the timing test.");

#ifndef GEODE_IS_IOS
    if (bot.renderer.recording)
        return std::string("The renderer is recording. Stop it and load the macro again to run "
                           "the timing test.");
#endif

    return std::nullopt;
}

std::string cleanupText(macro_repair::Report const& report) {
    std::vector<std::string> parts;

    auto add = [&](size_t count, char const* label) {
        if (count > 0)
            parts.push_back(fmt::format("{} ({})", label, count));
    };

    add(report.outOfOrderInputs, "inputs put back in order");
    add(report.duplicateInputs, "duplicate inputs removed");
    add(report.orphanReleases, "stray releases removed");
    add(report.invalidButtons, "invalid inputs removed");
    add(report.invalidFrames, "out-of-range inputs removed");
    add(report.outOfOrderFixes, "frame fixes put back in order");
    add(report.duplicateFixes, "duplicate frame fixes removed");
    add(report.invalidFixes, "broken frame fixes removed");

    if (report.badFramerate)
        parts.push_back("framerate reset to 240");

    std::string text;
    for (size_t i = 0; i < parts.size(); ++i)
        text += (i == 0 ? "" : ", ") + parts[i];

    return text;
}

std::optional<std::filesystem::path> makeBackup(std::filesystem::path const& path,
                                                std::string const& versionText) {
    std::error_code ec;
    std::filesystem::path target;

    for (int i = 0; i < 1000; ++i) {
        target = path;
        target += fmt::format(".v{}{}.bak", versionText, i == 0 ? "" : fmt::format("-{}", i));
        if (!std::filesystem::exists(target, ec))
            break;
    }

    std::filesystem::copy_file(path, target, std::filesystem::copy_options::none, ec);
    if (ec)
        return std::nullopt;

    return target;
}

bool writeReplay(BotReplay& replay, std::filesystem::path const& path) {
    auto dataResult = macro_conversion::exportData(replay, formatFor(path));
    if (dataResult.isErr())
        return false;

    auto data = std::move(dataResult).unwrap();
    if (data.empty())
        return false;

    std::filesystem::path temp;
    std::error_code ec;
    for (int i = 0; i < 1000; ++i) {
        auto candidate = path;
        candidate += i == 0 ? ".tmp" : fmt::format(".tmp-{}", i);
        bool exists = std::filesystem::exists(candidate, ec);
        if (ec)
            return false;
        if (!exists) {
            temp = std::move(candidate);
            break;
        }
    }
    if (temp.empty())
        return false;

    if (geode::utils::file::writeBinary(xdfs::toAsp(temp), data).isErr()) {
        std::filesystem::remove(temp, ec);
        return false;
    }

    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return false;
    }

    return true;
}

macro_repair::Candidate candidateFor(macro_repair::Decision const& decision) {
    macro_repair::Candidate c;
    c.inputShift = decision.inputShift;
    c.fixShift = decision.fixShift;
    c.edits = decision.edits;
    return c;
}

BotReplay buildFinal(Session const& session, macro_repair::Decision const& decision, bool stamp) {
    BotReplay out = session.base;
    auto candidate = candidateFor(decision);
    out.inputs = macro_repair::applyCandidate(session.base.inputs, candidate);
    out.frameFixes = macro_repair::applyFixShift(session.base.frameFixes, candidate);

    // Unfinished repairs keep the checkpoint releases, which the next search starts from.
    if (stamp)
        macro_repair::dropStrayReleases(out.inputs);

    if (!out.inputs.empty() && out.framerate > 0.f)
        out.duration = static_cast<float>(out.inputs.back().frame) / out.framerate;

    if (stamp)
        out.botInfo.version = getModVersionInt();

    return out;
}

void commit(std::shared_ptr<Session> session,
            macro_repair::Decision decision,
            bool stamp,
            std::string headline) {
    auto repaired = buildFinal(*session, decision, stamp);
    session->report.orphanReleases = session->base.inputs.size() - repaired.inputs.size();

    auto backup = makeBackup(session->path, session->version.text);
    if (!backup) {
        loadIntoBot(session->original, false);
        alertBox("Macro Repair",
                 "<cr>Nothing was changed.</c> A backup of the original macro could not be "
                 "created, so it was left untouched.");
        return;
    }

    if (!writeReplay(repaired, session->path)) {
        loadIntoBot(session->original, false);
        alertBox("Macro Repair",
                 fmt::format("<cr>Saving failed.</c> Your original macro is untouched. A copy was "
                             "also kept as <cy>{}</c>.",
                             xdfs::pathToString(backup->filename())));
        return;
    }

    loadIntoBot(repaired, true);
    g_resume.erase(pathKey(session->path));

    std::string body = headline;
    auto cleanup = cleanupText(session->report);
    if (!cleanup.empty())
        body += "\n\nCleanup: " + cleanup + ".";

    body += fmt::format("\n\nThe original was saved as <cy>{}</c>.",
                        xdfs::pathToString(backup->filename()));

    alertBox("Macro Repair", body);
}

// Stops the test playback and leaves the level paused at the start.
void endPlayback() {
    if (Bot::get().state == state::playing)
        Bot::togglePlaying();

    if (auto* pl = PlayLayer::get()) {
        pl->m_isPlatformer ? pl->resetLevelFromStart() : pl->resetLevel();
        pl->pauseGame(false);
    }
}

void conclude(bool tested, std::string const& skipReason) {
    if (!g_session)
        return;

    auto session = std::make_shared<Session>(std::move(*g_session));
    g_session.reset();
    hideStatus(*session);

    bool played = session->settingsApplied;
    restoreSettings(*session);
    if (played)
        endPlayback();

    macro_repair::Decision decision;
    if (tested && session->planner)
        decision = session->planner->decision();

    bool hasCleanup = !session->report.clean();

    if (!tested) {
        log::info("[Macro Repair] timing test skipped: {}", skipReason);

        if (!hasCleanup) {
            loadIntoBot(session->original, false);
            alertBox("Macro Repair",
                     "<cy>Timing was not tested, so the macro was not changed.</c>\n\n" +
                         skipReason + "\n\nThe macro file itself has no structural problems.");
            return;
        }

        std::string head = "<cg>Structural problems repaired.</c>\n\nTiming was not tested.\n\n" +
                           skipReason;
        commit(session, macro_repair::Decision{}, false, head);
        return;
    }

    log::info("[Macro Repair] decision: inputs {:+}, fixes {:+}, {} nudges, verified {}, pure {}, "
              "improved {}, baseline frame {}, final frame {}, {} trials",
              decision.inputShift,
              decision.fixShift,
              decision.edits.size(),
              decision.verified,
              decision.pure,
              decision.improved,
              decision.baselineProgress,
              decision.finalProgress,
              decision.trials);

    if (decision.verified) {
        std::string head;
        if (!decision.changed) {
            head = "<cg>No timing problems found.</c>\n\nThe macro played through in the test "
                   "run, so it is now marked as compatible with this version of xdBot.";
        } else {
            head = "<cg>Timing repaired.</c>\n\n" + describeChange(decision, session->traced) +
                   "\n\nThe macro now plays through in the test run.";
            if (decision.pure) {
                head += " Without any frame fixes, the replay also matches your original "
                        "recording frame for frame.";
            }
        }
        head += "\n\n" + testNote(*session);
        commit(session, decision, true, head);
        return;
    }

    if (decision.baselineInconclusive) {
        std::string head = "<cy>Timing test inconclusive.</c>\n\nThe level did not finish within "
                           "30 seconds of the last input. No timing changes were made.";
        if (hasCleanup) {
            commit(session, macro_repair::Decision{}, false, head);
        } else {
            loadIntoBot(session->original, false);
            alertBox("Macro Repair", head);
        }
        return;
    }

    if (decision.improved) {
        auto text = fmt::format(
            "A partial fix was found. {}\n\nThe replay now gets to frame <cy>{}</c> (<cy>{}%</c> of "
            "the macro) instead of frame <cy>{}</c> (<cy>{}%</c>), but does not play through "
            "yet.\n\n{}\n\nApply this and save? Loading the saved macro again continues from "
            "there.",
            describeChange(decision, session->traced),
            decision.finalProgress,
            percentOf(decision.finalProgress, session->lastInputFrame),
            decision.baselineProgress,
            percentOf(decision.baselineProgress, session->lastInputFrame),
            testNote(*session));

        geode::createQuickPopup(
            "Macro Repair",
            text,
            "Keep Original",
            "Apply Fix",
            [session, hasCleanup, decision](auto, bool apply) {
                if (apply) {
                    commit(session,
                           decision,
                           false,
                           "<cy>Timing partly repaired.</c>\n\nThe macro still does not play "
                           "through, so it was not marked as compatible.");
                    return;
                }

                g_declined.insert(pathKey(session->path));

                if (hasCleanup) {
                    commit(session,
                           macro_repair::Decision{},
                           false,
                           "<cg>Structural problems repaired.</c>\n\nThe timing fix was not "
                           "applied.");
                    return;
                }

                loadIntoBot(session->original, false);
            });
        return;
    }

    std::string where = session->traced
                            ? fmt::format("In the baseline, the replay stopped matching the "
                                          "recording around frame <cy>{}</c>.",
                                          decision.baselineProgress)
                            : fmt::format("The baseline died around frame <cy>{}</c>.",
                                          decision.baselineProgress);

    std::string head = fmt::format(
        "<cr>No verified timing fix found.</c>\n\n{} Something other than input timing may differ "
        "from where it was recorded, such as the level version, the accuracy mode, the seed, "
        "the TPS or Click Between Steps.\n\nTrials run: <cy>{}</c>. Inconclusive: <cy>{}</c>.\n{}",
        where,
        decision.trials,
        decision.inconclusiveTrials,
        testNote(*session));

    g_declined.insert(pathKey(session->path));

    if (hasCleanup) {
        commit(session, macro_repair::Decision{}, false, head);
        return;
    }

    loadIntoBot(session->original, false);
    alertBox("Macro Repair", head);
}

void startTrial() {
    if (!g_session)
        return;

    auto& session = *g_session;
    auto& bot = Bot::get();

    if (!PlayLayer::get())
        return cancelTest();

    if (!session.planner)
        return cancelTest();

    macro_repair::Candidate candidate;
    if (!session.planner->next(candidate)) {
        session.finishing = true;
        Loader::get()->queueInMainThread([] {
            if (g_session && g_session->finishing)
                conclude(true, "");
        });
        return;
    }

    if (!session.settingsApplied)
        applySettings(session);

    applyFixMode(session, candidate.withFixes);
    session.current = candidate;

    BotReplay replay = session.base;
    replay.inputs = macro_repair::applyCandidate(session.base.inputs, candidate);
    replay.frameFixes = macro_repair::applyFixShift(session.base.frameFixes, candidate);
    macro_repair::dropStrayReleases(replay.inputs);
    replay.canChangeFPS = false;
    replay.xdBotMacro = true;

    if (replay.inputs.empty())
        return cancelTest();

    session.lastInputFrame = replay.inputs.back().frame;
    session.watch.start(session.lastInputFrame, macro_repair::graceFrames(replay.framerate));

    if (session.traced)
        session.monitor.start(&session.recorded, replay.framerate);

    bot.replay = std::move(replay);
    bot.currentAction = 0;
    bot.currentFrameFix = 0;

    if (bot.state != state::playing) {
        Bot::togglePlaying();
        if (bot.state != state::playing)
            return cancelTest();
    }

    bot.restart = true;
    session.trialLive = true;
    Bot::updateMacroTPS();
    showStatus(session);
}

void endTrial(bool reachedEnd, int frame, bool inconclusive = false) {
    auto& session = *g_session;
    session.trialLive = false;

    macro_repair::Outcome outcome;
    outcome.reachedEnd = reachedEnd;
    outcome.inconclusive = inconclusive;
    outcome.traced = session.traced;

    uint64_t frames = static_cast<uint64_t>(std::max(frame, 0));
    outcome.progress = frames;

    if (session.traced) {
        auto alignment = session.monitor.best();
        outcome.alignShift = alignment.shift;
        outcome.alignAgree = alignment.agree;

        if (!reachedEnd) {
            outcome.progress =
                alignment.valid ? static_cast<uint64_t>(std::max<int64_t>(alignment.lastGood, 0))
                                : 0;
        }
    }

    log::info("[Macro Repair] trial {} ({}): {} -> {} at frame {}, progress {}, alignment {:+} "
              "({} frames)",
              session.planner->trials() + 1,
              session.planner->stageName(),
              describeCandidate(session.current),
              reachedEnd ? "reached the end" : "stopped",
              frame,
              outcome.progress,
              outcome.alignShift,
              outcome.alignAgree);

    session.planner->report(outcome);

    if (session.planner->done()) {
        session.finishing = true;
        Loader::get()->queueInMainThread([] {
            if (g_session && g_session->finishing)
                conclude(true, "");
        });
        return;
    }

    session.pendingNext = true;
}

void begin(std::filesystem::path const& path) {
    if (g_session)
        return;

    log::info("[Macro Repair] checking {}", xdfs::pathToString(path));

    auto loaded = macro_conversion::load(path);
    if (loaded.replay.inputs.empty()) {
        alertBox("Macro Repair", "This macro could not be read.");
        return;
    }

    g_session.emplace();
    auto& session = *g_session;

    session.path = path;
    session.original = loaded.replay;
    session.base = loaded.replay;
    session.version = macro_repair::describeVersion(session.original.botInfo.name,
                                                    session.original.botInfo.version);

    double framerate = session.base.framerate;
    session.report =
        macro_repair::repair(session.base.inputs, session.base.frameFixes, framerate, true);
    session.base.framerate = static_cast<float>(framerate);

    if (session.base.inputs.empty()) {
        g_session.reset();
        alertBox("Macro Repair", "This macro has no valid inputs left after checking it.");
        return;
    }

    session.style = macro_repair::inferFixStyle(session.base.inputs, session.base.frameFixes);
    session.traced = session.style == macro_repair::FixStyle::Frame &&
                     session.base.frameFixes.size() >= macro_repair::kMinTraceSamples;

    if (session.traced)
        session.recorded = macro_repair::traceFromFixes(session.base.frameFixes);

    macro_repair::Planner<ReplayInput>::Options options;
    options.traced = session.traced;
    options.hasFixes = session.style != macro_repair::FixStyle::None;
    options.framerate = framerate;
    options.boundaries = session.report.strayReleaseFrames;

    auto resume = g_resume.find(pathKey(path));
    if (resume != g_resume.end() &&
        resume->second.inputHash == macro_repair::inputHash(session.base.inputs))
        options.resume = resume->second.candidate;

    session.planner.emplace(session.base.inputs, std::move(options));
    session.lastInputFrame = session.base.inputs.back().frame;

    log::info("[Macro Repair] {} inputs, {} frame fixes ({}, {}), recorded on xdBot {}, {} "
              "problems found",
              session.base.inputs.size(),
              session.base.frameFixes.size(),
              styleName(session.style),
              session.traced ? "trace guided" : "death guided",
              session.version.text,
              session.report.changes());

    auto reason = blocker(session.base);
    if (reason)
        return conclude(false, *reason);

    auto* pl = PlayLayer::get();
    if (pl && pl->m_isPaused) {
        notify("The timing test starts when you resume the game", NotificationIcon::Info, 3.f);
        session.phase = Phase::Waiting;
        return;
    }

    session.phase = Phase::Running;
    startTrial();
}

}

void offer(std::filesystem::path const& path, BotReplay const& replay) {
    if (g_session)
        return;

    if (!Mod::get()->getSettingValue<bool>("macro_repair_prompt"))
        return;

    if (path.extension() == ".xd")
        return;

    auto version = macro_repair::describeVersion(replay.botInfo.name, replay.botInfo.version);
    log::info("[Macro Repair] loaded macro from bot '{}' version {} ({})",
              replay.botInfo.name,
              replay.botInfo.version,
              version.text);

    if (version.era != macro_repair::Era::Legacy)
        return;

    auto key = pathKey(path);
    if (g_declined.contains(key))
        return;

    auto text = fmt::format(
        "This macro was recorded using an older version of xdBot (<cy>v{}</c>) and may be prone "
        "to desync, would you like xdBot to check and test it for errors and, if found, repair "
        "them?",
        version.text);

    if (g_resume.contains(key))
        text += " The last check was stopped early and will continue from its best result.";

    geode::createQuickPopup("Older Macro Detected",
                            text,
                            "Not Now",
                            "Check",
                            [path, key](auto, bool check) {
                                if (!check) {
                                    g_declined.insert(key);
                                    return;
                                }
                                begin(path);
                            });
}

bool isTesting() {
    return g_session && g_session->phase == Phase::Running && Bot::get().state == state::playing;
}

bool interceptDeath() {
    if (!isTesting())
        return false;

    auto& session = *g_session;
    if (session.trialLive && !Bot::get().restart) {
        session.watch = macro_repair::TrialWatch();
        endTrial(false, Bot::getCurrentFrame());
    }

    return true;
}

bool interceptCompletion() {
    if (!isTesting())
        return false;

    auto& session = *g_session;
    if (session.trialLive && !Bot::get().restart) {
        session.watch = macro_repair::TrialWatch();
        endTrial(true, Bot::getCurrentFrame());
    }

    return true;
}

void onStep(PlayLayer* pl, int frame) {
    if (!g_session || g_session->phase != Phase::Running)
        return;

    auto& session = *g_session;
    auto& bot = Bot::get();

    if (session.pendingNext) {
        session.pendingNext = false;
        startTrial();
        return;
    }

    if (!session.trialLive || bot.restart)
        return;

    if (session.traced && pl->m_player1) {
        macro_repair::Sample sample;
        sample.frame = frame;
        sample.x1 = pl->m_player1->getPositionX();
        sample.y1 = pl->m_player1->getPositionY();
        sample.dual = pl->m_gameState.m_isDualMode && pl->m_player2;
        if (pl->m_player2) {
            sample.x2 = pl->m_player2->getPositionX();
            sample.y2 = pl->m_player2->getPositionY();
        }
        session.monitor.observe(sample);

        if (session.current.abortOnDivergence && session.monitor.allDead() &&
            session.monitor.observed() >= kMinObservedBeforeAbort) {
            session.watch = macro_repair::TrialWatch();
            endTrial(false, frame);
            return;
        }
    }

    bool completed = pl->m_levelEndAnimationStarted || pl->m_hasCompletedLevel;
    bool consumed = bot.currentAction >= bot.replay.inputs.size();

    auto observation = session.watch.observe(static_cast<uint64_t>(std::max(frame, 0)),
                                             completed,
                                             consumed);
    if (observation.signal == macro_repair::Signal::Running)
        return;

    if (observation.signal == macro_repair::Signal::Exhausted) {
        log::info("[Macro Repair] trial timed out after the last input at frame {}", observation.frame);
        endTrial(false, static_cast<int>(observation.frame), true);
        return;
    }

    endTrial(observation.signal == macro_repair::Signal::Reached,
             static_cast<int>(observation.frame));
}

void tick(PlayLayer* pl) {
    if (!g_session)
        return;

    auto& session = *g_session;

    if (session.phase == Phase::Waiting) {
        if (!pl->m_isPaused) {
            session.phase = Phase::Running;
            startTrial();
        }
        return;
    }

    if (!session.finishing && (Bot::get().state != state::playing || pl->m_isPracticeMode))
        cancelTest();
}

void cancelTest() {
    if (!g_session)
        return;

    auto session = std::move(*g_session);
    g_session.reset();
    hideStatus(session);
    restoreSettings(session);

    bool keep = session.planner && session.planner->hasImproved();
    if (keep) {
        g_resume[pathKey(session.path)] = {macro_repair::inputHash(session.base.inputs),
                                           session.planner->bestCandidate()};
    }

    loadIntoBot(session.original, session.trialLive);
    notify(keep ? "Macro repair stopped. Load the macro again to continue"
                : "Macro repair test cancelled",
           NotificationIcon::Warning,
           2.f);
}

}

// A test must never reach the game's own death or completion handling: a death would end
// the attempt, and a finished level would be saved to the player's stats.
class $modify(MacroRepairPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        for (auto name : {"PlayLayer::destroyPlayer",
                          "PlayLayer::levelComplete",
                          "PlayLayer::playEndAnimationToPos",
                          "PlayLayer::playPlatformerEndAnimationToPos"})
            (void)self.setHookPriorityPre(name, geode::Priority::VeryEarlyPre);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // The anticheat spike has to reach the game.
        if (object != m_anticheatSpike && (player == m_player1 || player == m_player2) &&
            macro_repair_flow::interceptDeath())
            return;

        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        if (!macro_repair_flow::interceptCompletion())
            PlayLayer::levelComplete();
    }

    void playEndAnimationToPos(CCPoint position) {
        if (!macro_repair_flow::interceptCompletion())
            PlayLayer::playEndAnimationToPos(position);
    }

    void playPlatformerEndAnimationToPos(CCPoint position, bool instant) {
        if (!macro_repair_flow::interceptCompletion())
            PlayLayer::playPlatformerEndAnimationToPos(position, instant);
    }
};
