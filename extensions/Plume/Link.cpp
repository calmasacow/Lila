// Plume to Unreal: the frames as an animated Sparse Volume Texture on a Heterogeneous Volume, or a flipbook material.

#include "Plume.h"

#include <lila/Command.h>
#include <lila/Graph.h>
#include <lila/Log.h>
#include <lila/Paths.h>
#include <lila/Tasks.h>
#include <lila/Transform.h>
#include <lila/UnrealLink.h>

#include <algorithm>

using namespace lila;
using namespace lila::scene;

namespace plume
{
namespace
{
json ueVec(const glm::dvec3& v)
{
    const math::Vector u = math::toUnreal(math::Vector(v));
    return json::array({u.x, u.y, u.z});
}
json rgb(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }

std::shared_ptr<link::RpcClient> connectedClient(const std::string& command)
{
    try
    {
        link::Link::get().ensureConnected();
    }
    catch (const std::exception& e)
    {
        throw CommandError(command + ": Unreal is not connected (" + e.what() + ")");
    }
    const json features = link::Link::get().status().value("features", json::array());
    if (std::find(features.begin(), features.end(), json("plume")) == features.end())
        throw CommandError(command + ": the LilaLink plugin predates Plume. Rebuild it from Lila's ue/LilaLink");
    std::shared_ptr<link::RpcClient> client = link::Link::get().client();
    if (!client)
        throw CommandError(command + ": Unreal is not connected");
    return client;
}

json send(const std::string& command, const char* method, const json& params, size_t count)
{
    std::shared_ptr<link::RpcClient> client = connectedClient(command);
    link::RpcResult r = client->call(method, params, link::placementTimeoutMs(count));
    if (!r.ok)
        throw CommandError(command + ": " + r.error);
    if (r.result.contains("warnings"))
        for (const json& w : r.result["warnings"])
            log::warn("{}: {}", command, w.is_string() ? w.get<std::string>() : w.dump());
    return r.result;
}

NodeId domainNamed(Graph& g, const Args& a, const char* command)
{
    for (const std::string& name : a.objects())
        if (Node* n = g.find(name); n && isDomain(*n))
            return n->id();
    throw CommandError(std::string(command) + ": select or name a Plume domain");
}
} // namespace

void registerLink(ext::Context& ctx)
{
    using T = ArgType;
    ctx.registerCommand({
        .name = "unrealSendPlume",
        .doc = "Send a Plume domain's frames to the connected Unreal level: an animated Sparse Volume Texture on a Heterogeneous Volume, "
               "with MF_LilaPlume for your own materials and an instance of M_LilaPlume. Simulates as needed.",
        .positionalDoc = "domain (default the selection)",
        .flags = {{"start", "s", T::Int, nullptr, "First frame. Default is the domain's start frame."},
                  {"end", "e", T::Int, nullptr, "Last frame. Default start + 59."},
                  {"folder", "f", T::String, "/Game/Lila/Plume", "Content folder."}},
        .undoable = false,
        .run = [](const Args& a) -> json {
            Graph& g = Graph::current();
            const NodeId id = domainNamed(g, a, "unrealSendPlume");
            connectedClient("unrealSendPlume");
            // A transform set a moment ago reaches the world matrix only when the graph evaluates.
            g.evaluate();
            const Node& n = *g.node(id);
            const glm::dmat4 world = n.as<glm::dmat4>(Transform::kWorldMatrix);
            const int64_t start = a.has("start") ? a.get<int64_t>("start") : whole(n, "startFrame");
            const int64_t end = a.has("end") ? a.get<int64_t>("end") : start + 59;
            if (end < start)
                throw CommandError("unrealSendPlume: the end frame is before the start frame");
            const std::filesystem::path dir = link::cacheDir() / "plume" / n.name();
            // Every frame lies on one lattice of voxels; a file sequence's is its first frame's.
            glm::dmat4 lattice(0.0);
            bool found = false;
            glm::ivec3 hi(1);
            json files = json::array();
            std::vector<std::shared_ptr<const Frame>> frames;
            progress::Scope scope("Plume to Unreal", double(end - start + 1) * 2.0);
            for (int64_t f = start; f <= end; ++f)
            {
                progress::checkCancel();
                std::shared_ptr<const Frame> frame = frameAt(g, id, f);
                if (!frame)
                    throw CommandError("unrealSendPlume: frame " + std::to_string(f) + " has nothing: check the start frame and the cache files");
                if (frame->voxels() > 0)
                {
                    if (found && frame->lattice() != lattice)
                        throw CommandError("unrealSendPlume: frame " + std::to_string(f) + "'s file has a different voxel grid from the first");
                    lattice = frame->lattice();
                    found = true;
                    hi = glm::max(hi, frame->indexToDomain ? frame->lo + frame->size : frame->dims);
                }
                frames.push_back(std::move(frame));
                scope.step();
            }
            if (!found)
                throw CommandError("unrealSendPlume: every frame is empty");
            for (size_t i = 0; i < frames.size(); ++i)
            {
                progress::checkCancel();
                std::shared_ptr<const Frame> frame = frames[i];
                if (frame->voxels() == 0)
                {
                    // An empty frame has no lattice of its own; Unreal wants every frame on the same one.
                    auto blank = std::make_shared<Frame>(*frame);
                    blank->indexToDomain = lattice;
                    frame = blank;
                }
                const std::filesystem::path file = framePath(paths::toUtf8(dir / (n.name() + ".####.vdb")), int64_t(i));
                writeVdb(file, *frame, world, {});
                files.push_back(paths::toUtf8(file));
                scope.step();
            }
            // The receiver places voxel (0, 0, 0)'s corner from these and takes each file's own offset from there.
            const glm::dmat4 toWorld = world * lattice;
            const Look look = lookOf(n);
            const glm::vec3 albedo = look.smokeColor * (1.0f - look.absorption);
            return send("unrealSendPlume", "placePlume",
                        {{"files", files},
                         {"grids", {{"density", "density"}, {"temperature", "temperature"}, {"flame", "flames"}, {"velocity", "vel"}}},
                         {"startFrame", start},
                         {"frameRate", fps()},
                         {"folder", a.get<std::string>("folder", "/Game/Lila/Plume")},
                         {"name", n.name()},
                         {"label", n.path()},
                         {"centre", ueVec(glm::dvec3(toWorld * glm::dvec4(glm::dvec3(hi - 1) * 0.5, 1.0)))},
                         {"axes", json::array({ueVec(glm::dvec3(toWorld[0])), ueVec(glm::dvec3(toWorld[1])), ueVec(glm::dvec3(toWorld[2]))})},
                         {"resolution", {hi.x, hi.y, hi.z}},
                         {"densityScale", look.smokeDensity},
                         {"scatterColor", rgb(albedo)},
                         {"absorptionColor", rgb(glm::vec3(1.0f) - albedo)},
                         {"fireGrid", look.fireSource == FireSource::Flame ? "flames" : "temperature"},
                         {"fireIntensity", look.fireIntensity * kFireRadiance},
                         {"fireTemperature", look.fireTemperature},
                         {"fireTint", rgb(look.fireTint)},
                         {"temperatureRange", look.temperatureRange}},
                        files.size());
        },
    });
    ctx.registerCommand({
        .name = "unrealSendPlumeFlipbook",
        .doc = "Render a Plume domain's flipbook and send it to Unreal: the sheets, MF_LilaFlipbookMotion for your own materials, and an "
               "instance of M_LilaPlumeFlipbook for a Niagara sprite.",
        .positionalDoc = "domain (default the selection)",
        .flags = {{"start", "s", T::Int, nullptr, "First frame. Default is the domain's start frame."},
                  {"end", "e", T::Int, nullptr, "Last frame. Default start + 31."},
                  {"cellSize", "cs", T::Int, 256, "Pixels per frame.", {}, {}, 16.0, 2048.0},
                  {"loop", "l", T::Int, 0, "Frames at the end crossfaded into the start, so it loops.", {}, {}, 0.0},
                  {"folder", "f", T::String, "/Game/Lila/Plume", "Content folder."}},
        .undoable = false,
        .run = [](const Args& a) -> json {
            Graph& g = Graph::current();
            const NodeId id = domainNamed(g, a, "unrealSendPlumeFlipbook");
            connectedClient("unrealSendPlumeFlipbook");
            const std::string name = g.node(id)->name() + "_Flipbook";
            json call = {{"args", {g.path(id)}}, {"path", paths::toUtf8(link::cacheDir() / "plume" / name)}};
            for (const char* f : {"start", "end", "cellSize", "loop"})
                if (a.has(f))
                    call[f] = a.flags.at(f);
            json params = ops::execute("plumeExportFlipbook", call);
            params["name"] = name;
            params["folder"] = a.get<std::string>("folder", "/Game/Lila/Plume");
            return send("unrealSendPlumeFlipbook", "plumeFlipbook", params, 4);
        },
    });
}
} // namespace plume
