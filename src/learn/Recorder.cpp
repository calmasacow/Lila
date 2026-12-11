#include "learn/Recorder.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "io/SceneFile.h"
#include "learn/Checks.h"
#include "learn/Ghosts.h"
#include "ops/Command.h"
#include "ops/Undo.h"
#include "stream/ChangeStream.h"

#include <chrono>
#include <format>
#include <fstream>
#include <map>
#include <set>

namespace lila::learn::recorder
{
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
struct State
{
    bool active = false;
    Options options;
    fs::path dir;
    std::ofstream journal;
    Clock::time_point started;
    std::string startedIso;
    double lastCheckpoint = 0.0;
    int checkpoints = 0;
    int markers = 0;
    int commands = 0;
    int lines = 0;
    json checkpointList = json::array();
    std::set<std::string> commandNames;
    uint64_t subscription = 0;
    std::map<int, std::function<void()>> listeners;
    int nextListener = 1;
    bool installed = false;
    bool writingCheckpoint = false;
    std::string lastCommand;
    /** The edit since the last step boundary, as "command|first argument"; empty when there is none. */
    std::string pendingEdit;
};

State& state()
{
    static State s;
    return s;
}

double now()
{
    State& s = state();
    return std::chrono::duration<double>(Clock::now() - s.started).count();
}

void write(json event)
{
    State& s = state();
    if (!s.active || !s.journal)
        return;
    if (!event.contains("t"))
        event["t"] = now();
    s.journal << event.dump() << '\n';
    s.journal.flush();
    ++s.lines;
}

void notify()
{
    auto listeners = state().listeners;
    for (auto& [id, fn] : listeners)
        fn();
}

/** Commands that read and don't change anything are left out; selection and scene changes stay, as replay needs them. */
bool worthRecording(const CommandDef* def, std::string_view name)
{
    if (name.starts_with("lesson") || name == "aliases")
        return false;
    if (name.starts_with("select") || name == "newScene" || name == "openScene" || name == "undo" || name == "redo")
        return true;
    return def && def->undoable;
}

std::string checkpoint(const std::string& reason, json extra = json::object())
{
    State& s = state();
    const std::string rel = std::format("checkpoints/{:04}.lila", s.checkpoints++);
    s.writingCheckpoint = true;
    try
    {
        io::saveCopy(s.dir / rel);
    }
    catch (const std::exception& e)
    {
        s.writingCheckpoint = false;
        log::warn("Apprentice: checkpoint {} not written: {}", rel, e.what());
        return {};
    }
    try
    {
        ghosts::write(s.dir / paths::fromUtf8(ghosts::besideCheckpoint(rel)));
    }
    catch (const std::exception& e)
    {
        log::warn("Apprentice: ghost for {} not written: {}", rel, e.what());
    }
    s.writingCheckpoint = false;
    const double t = now();
    s.lastCheckpoint = t;
    json summary = checks::summarize();
    s.checkpointList.push_back({{"file", rel}, {"t", t}, {"reason", reason}, {"line", s.lines}});
    json event = {{"type", "checkpoint"}, {"t", t}, {"file", rel}, {"reason", reason}, {"summary", summary}};
    event.update(extra);
    write(event);
    return rel;
}

void writeManifest()
{
    State& s = state();
    json signatures = json::object();
    for (const std::string& name : s.commandNames)
        if (const CommandDef* def = ops::find(name))
        {
            json flags = json::array();
            for (const FlagDef& f : def->flags)
                flags.push_back(f.name);
            signatures[name] = flags;
        }
    json m = {{"format", 1},
              {"kind", "lilaRecording"},
              {"lila", version::number()},
              {"started", s.startedIso},
              {"duration", now()},
              {"markers", s.markers},
              {"commands", s.commands},
              {"checkpoints", s.checkpointList},
              {"signatures", signatures}};
    std::ofstream out(s.dir / "recording.json", std::ios::binary);
    out << m.dump(2) << '\n';
}

/** What makes two edits the same step: the command and the first thing it names. */
std::string editKey(std::string_view name, const json& call)
{
    std::string key(name);
    if (call.is_object())
        if (auto it = call.find("args"); it != call.end())
        {
            const json first = it->is_array() ? (it->empty() ? json() : (*it)[0]) : *it;
            key += "|" + (first.is_string() ? first.get<std::string>() : first.dump());
        }
    return key;
}

/** Ends the pending edit's step before a different one starts (auto steps). */
void autoBoundary(std::string_view name, const json& call)
{
    State& s = state();
    if (!s.active || !s.options.autoSteps || s.pendingEdit.empty() || io::loading())
        return;
    // Undo and redo belong to the step they take back; queries never become edits. A selection starts the next step,
    // since it picks what that step works on.
    if (name == "undo" || name == "redo" || name.starts_with("lesson"))
        return;
    const CommandDef* def = ops::find(name);
    const bool selection = name.starts_with("select");
    if (!def || (!def->undoable && !selection) || editKey(name, call) == s.pendingEdit || UndoStack::get().chunkOpen())
        return;
    s.pendingEdit.clear();
    checkpoint("auto");
}

void onExecute(const ExecuteEvent& e)
{
    State& s = state();
    if (s.writingCheckpoint)
        return;
    static uint64_t undoBefore = 0;
    if (!e.done)
    {
        autoBoundary(e.name, e.call);
        undoBefore = UndoStack::get().newestId();
        return;
    }
    if (!s.active || !e.ok)
        return;
    const CommandDef* def = ops::find(e.name);
    if (!worthRecording(def, e.name))
        return;
    // Panels refresh by calling undoable commands as queries; a call counts when it left an undo step, or ran inside
    // a chunk someone else opened (adjust-last-op re-running the newest step, a tool's drag).
    const bool alwaysKept = e.name.starts_with("select") || e.name == "newScene" || e.name == "openScene" || e.name == "undo" || e.name == "redo";
    const bool inChunk = UndoStack::get().chunkOpen();
    if (!alwaysKept && !inChunk && UndoStack::get().newestId() == undoBefore)
        return;
    const std::string source = ops::agentCalling() ? "agent" : e.source == CallSource::UI ? "ui" : "script";
    json event = {{"type", "command"}, {"command", std::string(e.name)}, {"call", e.call.is_null() ? json::object() : e.call}, {"source", source}};
    // Re-running the command just recorded with new settings (adjust-last-op) replaces that call in the lesson.
    if (inChunk && s.lastCommand == e.name)
        event["amends"] = true;
    s.lastCommand = std::string(e.name);
    if (!e.name.starts_with("select") && e.name != "undo" && e.name != "redo" && !event.value("amends", false))
        s.pendingEdit = editKey(e.name, e.call);
    if (def && def->version != 1)
        event["v"] = def->version;
    write(std::move(event));
    s.commandNames.insert(std::string(e.name));
    ++s.commands;
    tick();
}

void onStream(const json& m)
{
    State& s = state();
    if (!s.active || s.writingCheckpoint)
        return;
    const std::string type = m.value("type", std::string());
    if (type == "resync")
    {
        write({{"type", "resync"}, {"reason", m.value("reason", std::string())}});
        return;
    }
    if (type != "group")
        return;
    json created = json::array(), deleted = json::array(), kinds = json::object();
    json selection;
    for (const json& c : m.value("changes", json::array()))
    {
        const std::string kind = c.value("kind", std::string());
        kinds[kind] = kinds.value(kind, 0) + 1;
        if (kind == "created")
            created.push_back(c.value("path", std::string()));
        else if (kind == "deleted")
            deleted.push_back(c.value("path", std::string()));
        else if (kind == "selection")
            selection = c.value("paths", json::array());
    }
    json g = {{"type", "group"}, {"command", m.value("command", std::string())}, {"source", m.value("source", std::string())}, {"kinds", kinds}};
    if (!created.empty())
        g["created"] = created;
    if (!deleted.empty())
        g["deleted"] = deleted;
    if (m.value("undo", false))
        g["undo"] = true;
    if (m.value("redo", false))
        g["redo"] = true;
    write(g);
    // Strokes and other tool edits have no command; a run of them is one step.
    // An open chunk means a command is about to amend the newest step (adjust-last-op takes its result back first).
    if (m.value("source", std::string()) == "interactive" && !UndoStack::get().chunkOpen() && (kinds.contains("value") || kinds.contains("created") || kinds.contains("deleted")))
    {
        if (!s.pendingEdit.empty() && s.pendingEdit != "interactive" && s.options.autoSteps)
        {
            s.pendingEdit.clear();
            checkpoint("auto");
        }
        s.pendingEdit = "interactive";
    }
    if (!selection.is_null())
        write({{"type", "selection"}, {"paths", selection}});
}
} // namespace

fs::path recordingsDir()
{
    return paths::userConfigDir() / "recordings";
}

void install()
{
    State& s = state();
    if (s.installed)
        return;
    s.installed = true;
    ops::addExecuteListener(onExecute);
}

bool start(const Options& options, std::string* err)
{
    install();
    State& s = state();
    if (s.active)
    {
        if (err)
            *err = "already recording to " + paths::toUtf8(s.dir);
        return false;
    }
    const auto wall = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    s.startedIso = std::format("{:%FT%TZ}", wall);
    fs::path dir = options.dir;
    if (dir.empty())
    {
        // Named by local time, as the author remembers when they recorded.
        const auto local = std::chrono::zoned_time(std::chrono::current_zone(), wall).get_local_time();
        dir = recordingsDir() / std::format("{:%Y-%m-%d_%H%M%S}", local);
        for (int n = 2; fs::exists(dir); ++n)
            dir = recordingsDir() / std::format("{:%Y-%m-%d_%H%M%S}-{}", local, n);
    }
    std::error_code ec;
    fs::create_directories(dir / "checkpoints", ec);
    s.journal = std::ofstream(dir / "journal.jsonl", std::ios::binary | std::ios::trunc);
    if (ec || !s.journal)
    {
        if (err)
            *err = "can't write " + paths::toUtf8(dir);
        return false;
    }
    s.options = options;
    s.dir = dir;
    s.started = Clock::now();
    s.lastCheckpoint = 0.0;
    s.checkpoints = s.markers = s.commands = s.lines = 0;
    s.lastCommand.clear();
    s.pendingEdit.clear();
    s.checkpointList = json::array();
    s.commandNames.clear();
    s.active = true;
    write({{"type", "start"}, {"lila", version::number()}, {"scene", paths::toUtf8(io::currentPath())}});
    checkpoint("start");
    s.subscription = stream::subscribe(onStream, {}, "apprentice.recorder");
    log::info("Apprentice: recording to {}", paths::toUtf8(dir));
    notify();
    return true;
}

fs::path stop()
{
    State& s = state();
    if (!s.active)
        return {};
    stream::flush();
    checkpoint("end");
    write({{"type", "stop"}});
    if (s.subscription)
        stream::unsubscribe(s.subscription);
    s.subscription = 0;
    writeManifest();
    s.journal.close();
    s.active = false;
    log::info("Apprentice: recording saved to {} ({} commands, {} markers)", paths::toUtf8(s.dir), s.commands, s.markers);
    notify();
    return s.dir;
}

bool active()
{
    return state().active;
}

fs::path dir()
{
    return state().dir;
}

double elapsed()
{
    return state().active ? now() : 0.0;
}

int markerCount()
{
    return state().markers;
}

int commandCount()
{
    return state().commands;
}

int marker(const std::string& noteText)
{
    State& s = state();
    if (!s.active)
        return -1;
    stream::flush();
    const int index = s.markers++;
    s.pendingEdit.clear();
    checkpoint("marker", {{"marker", index}, {"note", noteText}});
    notify();
    return index;
}

void note(const std::string& type, json data)
{
    if (!state().active)
        return;
    if (!data.is_object())
        data = {{"value", data}};
    data["type"] = type;
    write(std::move(data));
}

void tick()
{
    State& s = state();
    if (!s.active || s.options.checkpointEvery <= 0.0 || io::loading())
        return;
    if (now() - s.lastCheckpoint >= s.options.checkpointEvery)
        checkpoint("periodic");
}

int onChanged(std::function<void()> fn)
{
    State& s = state();
    const int id = s.nextListener++;
    s.listeners[id] = std::move(fn);
    return id;
}

void removeOnChanged(int id)
{
    state().listeners.erase(id);
}
} // namespace lila::learn::recorder
