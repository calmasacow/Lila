#include "render/DriverGuard.h"

#include "core/Log.h"
#include "core/Paths.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace lila::render::driverGuard
{
namespace
{
std::mutex gMutex;
std::string gKey;
std::string gDriver;
std::map<std::string, bool, std::less<>> gBlocked;
std::map<std::string, bool, std::less<>> gBuilt;
std::map<std::string, std::string, std::less<>> gContent;

std::string keyFor(std::string_view what)
{
    auto it = gContent.find(what);
    return it == gContent.end() ? gKey : gKey + " content " + it->second;
}

fs::path dir() { return paths::userConfigDir() / "gpu-guard"; }

unsigned long ownPid()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return 0;
#endif
}

bool running(unsigned long pid)
{
#ifdef _WIN32
    if (pid == 0 || pid == ownPid())
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
#else
    (void)pid;
    return false;
#endif
}

std::string readLine(const fs::path& p, int index)
{
    std::ifstream in(p);
    std::string line;
    for (int i = 0; i <= index; ++i)
        if (!std::getline(in, line))
            return {};
    return line;
}

/** Turns a marker left by a dead process into a block, then reads whether the block matches this GPU and driver. */
bool check(std::string_view what)
{
    std::error_code ec;
    const fs::path building = dir() / (std::string(what) + ".building");
    const fs::path blockedFile = dir() / (std::string(what) + ".blocked");
    if (fs::exists(building, ec))
    {
        const std::string key = readLine(building, 0);
        // Another instance may be part way through the same work right now.
        if (!running(std::stoul("0" + readLine(building, 1))))
        {
            fs::rename(building, blockedFile, ec);
            if (!ec && key == keyFor(what))
                log::warn("render: the GPU driver crashed building {} last time; it stays off on this GPU until the driver or shader changes", what);
        }
    }
    if (!fs::exists(blockedFile, ec))
        return false;
    if (readLine(blockedFile, 0) == keyFor(what))
        return true;
    fs::remove(blockedFile, ec);
    return false;
}
} // namespace

void setDevice(std::string key)
{
    std::lock_guard lock(gMutex);
    gKey = std::move(key);
    gBlocked.clear();
}

std::string device()
{
    std::lock_guard lock(gMutex);
    return gKey;
}

void setContent(std::string_view what, std::string content)
{
    std::lock_guard lock(gMutex);
    gContent.insert_or_assign(std::string(what), std::move(content));
    if (auto it = gBlocked.find(what); it != gBlocked.end())
        gBlocked.erase(it);
}

void setDriver(std::string driver)
{
    std::lock_guard lock(gMutex);
    gDriver = std::move(driver);
}

std::string driver()
{
    std::lock_guard lock(gMutex);
    return gDriver;
}

void setOutcome(std::string_view what, bool built)
{
    std::lock_guard lock(gMutex);
    gBuilt.insert_or_assign(std::string(what), built);
}

std::string outcome(std::string_view what)
{
    {
        std::lock_guard lock(gMutex);
        if (auto it = gBuilt.find(what); it != gBuilt.end())
            return it->second ? "built" : "failed";
    }
    return blocked(what) ? "blocked" : "";
}

bool blocked(std::string_view what)
{
    std::lock_guard lock(gMutex);
    if (gKey.empty())
        return false;
    auto it = gBlocked.find(what);
    if (it == gBlocked.end())
        it = gBlocked.emplace(std::string(what), check(what)).first;
    return it->second;
}

void begin(std::string_view what)
{
    std::lock_guard lock(gMutex);
    if (gKey.empty())
        return;
    std::error_code ec;
    fs::create_directories(dir(), ec);
    std::ofstream out(dir() / (std::string(what) + ".building"), std::ios::trunc);
    out << keyFor(what) << '\n' << ownPid() << '\n';
}

void end(std::string_view what)
{
    std::lock_guard lock(gMutex);
    std::error_code ec;
    fs::remove(dir() / (std::string(what) + ".building"), ec);
}

void clear(std::string_view what)
{
    std::lock_guard lock(gMutex);
    std::error_code ec;
    fs::remove(dir() / (std::string(what) + ".building"), ec);
    fs::remove(dir() / (std::string(what) + ".blocked"), ec);
    gBlocked.insert_or_assign(std::string(what), false);
}
} // namespace lila::render::driverGuard
