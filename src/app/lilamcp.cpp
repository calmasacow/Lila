// lila-mcp: a stdio MCP server that forwards every message to the running Lila's HTTP MCP server. It is for agents that can
// only start a local process: it reads the address and token from Lila's mcp.json, so the agent's config holds no secret.

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace
{
namespace fs = std::filesystem;
using json = nlohmann::json;

fs::path envPath(const char* name)
{
    const char* v = std::getenv(name);
    return v && *v ? fs::path(v) : fs::path();
}

/** Same rules as Lila's paths::userConfigDir. */
fs::path configDir()
{
    if (fs::path over = envPath("LILA_CONFIG_DIR"); !over.empty())
        return over;
#ifdef _WIN32
    return envPath("APPDATA") / "Lila";
#elif defined(__APPLE__)
    return envPath("HOME") / "Library" / "Application Support" / "Lila";
#else
    fs::path base = envPath("XDG_CONFIG_HOME");
    return (base.empty() ? envPath("HOME") / ".config" : base) / "Lila";
#endif
}

struct Target
{
    std::string host;
    int port = 0;
    std::string path;
    std::string token;
};

/** Read on every message, so a Lila restarted on another port is found without restarting the agent. */
std::optional<Target> readTarget(std::string& why)
{
    std::ifstream in(configDir() / "mcp.json", std::ios::binary);
    json info = in ? json::parse(in, nullptr, false) : json();
    if (!info.is_object() || !info.contains("url") || !info["url"].is_string())
    {
        why = "Lila's MCP server has never run on this computer. Start Lila and turn on its MCP server (status bar MCP button).";
        return std::nullopt;
    }
    std::string url = info["url"].get<std::string>();
    const std::string scheme = "http://";
    size_t hostStart = url.starts_with(scheme) ? scheme.size() : 0;
    size_t colon = url.find(':', hostStart);
    size_t slash = url.find('/', hostStart);
    if (colon == std::string::npos || slash == std::string::npos || colon > slash)
    {
        why = "Lila's mcp.json has an address this helper cannot read: " + url;
        return std::nullopt;
    }
    Target t;
    t.host = url.substr(hostStart, colon - hostStart);
    t.port = std::atoi(url.substr(colon + 1, slash - colon - 1).c_str());
    t.path = url.substr(slash);
    t.token = info.value("token", "");
    return t;
}

std::mutex outMutex;

void emit(const json& msg)
{
    std::scoped_lock lock(outMutex);
    std::cout << msg.dump(-1, ' ', false, json::error_handler_t::replace) << '\n' << std::flush;
}

void emitError(const json& id, const std::string& message)
{
    emit({{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", -32000}, {"message", message}}}});
}

/** Emits each complete event's data in buffer and leaves the unfinished tail. */
void drainEvents(std::string& buffer)
{
    for (size_t end; (end = buffer.find("\n\n")) != std::string::npos;)
    {
        std::istringstream event(buffer.substr(0, end));
        buffer.erase(0, end + 2);
        std::string data;
        for (std::string line; std::getline(event, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.starts_with("data:"))
                data += line.substr(line.size() > 5 && line[5] == ' ' ? 6 : 5);
        }
        if (json msg = json::parse(data, nullptr, false); !data.empty() && !msg.is_discarded())
            emit(msg);
    }
}

void forward(const std::string& line)
{
    json msg = json::parse(line, nullptr, false);
    if (msg.is_discarded())
    {
        emit({{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", "parse error"}}}});
        return;
    }
    // Only a request (method and id) is owed an answer when Lila cannot be reached.
    const bool request = msg.is_object() && msg.contains("method") && msg.contains("id");
    const json id = request ? msg["id"] : json();

    std::string why;
    std::optional<Target> target = readTarget(why);
    if (!target)
    {
        if (request)
            emitError(id, why);
        return;
    }

    httplib::Client client(target->host, target->port);
    client.set_connection_timeout(5);
    client.set_read_timeout(24 * 3600);

    httplib::Request req;
    req.method = "POST";
    req.path = target->path;
    req.body = line;
    req.set_header("Content-Type", "application/json");
    req.set_header("Accept", "application/json, text/event-stream");
    req.set_header("Authorization", "Bearer " + target->token);

    bool stream = false;
    int status = 0;
    std::string buffer;
    req.response_handler = [&](const httplib::Response& r) {
        status = r.status;
        stream = r.get_header_value("Content-Type").find("text/event-stream") != std::string::npos;
        return true;
    };
    req.content_receiver = [&](const char* data, size_t size, uint64_t, uint64_t) {
        buffer.append(data, size);
        if (stream && status == 200)
            drainEvents(buffer);
        return true;
    };

    httplib::Result res = client.send(req);
    if (!res)
    {
        if (request)
            emitError(id, "Lila isn't running or its MCP server is off (status bar MCP button).");
        return;
    }
    if (status == 401)
    {
        if (request)
            emitError(id, "Lila refused the token. Restart the agent, and if that doesn't help, restart Lila.");
        return;
    }
    if (status == 202 || buffer.empty())
        return;
    if (stream)
    {
        buffer += "\n\n";
        drainEvents(buffer);
        return;
    }
    json reply = json::parse(buffer, nullptr, false);
    if (!reply.is_discarded())
        emit(reply);
    else if (request)
        emitError(id, "Lila answered with HTTP " + std::to_string(status));
}
} // namespace

int main()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::mutex m;
    std::condition_variable done;
    std::atomic<int> inFlight = 0;
    // Each message on its own thread: a long tool call must not hold up a ping or a cancellation behind it.
    for (std::string line; std::getline(std::cin, line);)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos)
            continue;
        ++inFlight;
        std::thread([line, &inFlight, &m, &done] {
            forward(line);
            std::scoped_lock lock(m);
            --inFlight;
            done.notify_all();
        }).detach();
    }
    std::unique_lock lock(m);
    done.wait(lock, [&] { return inFlight == 0; });
    return 0;
}
