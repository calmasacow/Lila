#include "particles/ParticlePresets.h"

#include "core/Profile.h"
#include "ops/Command.h"
#include "scene/Graph.h"

#include <format>

namespace lila::particles
{
namespace
{
json call(const char* name, json args = json::array(), json flags = json::object())
{
    json c = flags;
    c["args"] = std::move(args);
    return ops::execute(name, c);
}

struct Step
{
    const char* type;
    json values = json::object();
    /** Inputs of this node fed by the collider (the emitter itself unless another mesh was given). */
    std::vector<const char*> colliderInputs = {};
};

struct PresetDef
{
    const char* id;
    const char* label;
    const char* doc;
    /** Emitter made when none is given: "sphere" (a small ball) or "sky" (a wide plane overhead). */
    const char* emitter;
    std::vector<Step> steps;
    /** Exposed on the modifier so it can be keyed or driven (a cry attribute). */
    json rate;
};

const json kWhite = json::array({1, 1, 1, 1});

const std::vector<PresetDef>& defs()
{
    static const std::vector<PresetDef> d = {
        {"tears", "Tears",
         "Drops from the eye corners that stick to the face, slide down it, gather, drip off the chin and splash. Paint a tearMask "
         "attribute on the eye corners and drive Rate to cry.",
         "sphere",
         {{"ParticleEmit", {{"source", "faces"}, {"rate", 6.0}, {"maskAttribute", "tearMask"}, {"speed", 2.0}, {"spread", 30.0}, {"size", 0.12},
                            {"sizeRandom", 0.4}, {"lifetime", 8.0}, {"color", json::array({0.8, 0.9, 1.0, 1.0})}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleSolver"},
          {"ParticleCollide", {{"stick", 1.0}, {"bounce", 0.0}, {"thickness", 0.03}}, {"collider"}},
          {"ParticleStickSlide", {{"slide", 0.2}, {"friction", 1.5}, {"detachAngle", 100.0}, {"thickness", 0.03}}, {"collider"}},
          {"ParticleSeparate", {{"merge", true}, {"mergeOverlap", 0.4}}},
          {"ParticleSpawnOnEvent", {{"event", "death"}, {"count", 6}, {"speed", 60.0}, {"spread", 70.0}, {"sizeScale", 0.35}, {"lifetime", 0.4}}},
          {"ParticleDisplay", {{"mode", "spheres"}}}},
         6.0},
        {"sweatFlick", "Sweat Flick", "Droplets flung off a moving surface, falling and breaking up on the ground.", "sphere",
         {{"ParticleEmit", {{"source", "faces"}, {"rate", 40.0}, {"speed", 150.0}, {"spread", 40.0}, {"inherit", 1.0}, {"size", 0.08}, {"lifetime", 1.5},
                            {"lifetimeRandom", 0.4}, {"color", json::array({0.85, 0.9, 1.0, 1.0})}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleDrag", {{"drag", 0.3}}},
          {"ParticleSolver"},
          {"ParticleSpawnOnEvent", {{"event", "death"}, {"count", 3}, {"speed", 40.0}, {"sizeScale", 0.4}, {"lifetime", 0.3}}},
          {"ParticleDisplay", {{"mode", "spheres"}}}},
         40.0},
        {"sparks", "Sparks", "A burst and a stream of hot sparks that fall, cool and streak.", "sphere",
         {{"ParticleEmit", {{"source", "points"}, {"rate", 100.0}, {"burst", 200}, {"burstFrame", 2}, {"speed", 600.0}, {"speedRandom", 0.6}, {"spread", 60.0}, {"size", 0.3},
                            {"lifetime", 0.8}, {"lifetimeRandom", 0.5}, {"color", json::array({1.0, 0.55, 0.12, 1.0})}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleDrag", {{"drag", 0.5}}},
          {"ParticleSolver"},
          {"ParticleOverLife", {{"name", "Cd"}, {"ramp", "0:1,1,1; 0.6:1,0.4,0.2; 1:0.3,0.05,0.02"}}},
          {"ParticleTrails", {{"length", 6}}},
          {"ParticleDisplay", {{"mode", "points"}, {"velocityScale", 0.02}}}},
         100.0},
        {"dustKick", "Dust Kick", "A puff of dust thrown up from a surface that billows, drifts and settles.", "sphere",
         {{"ParticleEmit", {{"source", "faces"}, {"rate", 0.0}, {"burst", 300}, {"burstFrame", 2}, {"speed", 80.0}, {"spread", 80.0}, {"size", 2.0}, {"sizeRandom", 0.5},
                            {"lifetime", 2.0}, {"lifetimeRandom", 0.4}, {"color", json::array({0.55, 0.47, 0.36, 1.0})}}},
          {"ParticleAgeKill"},
          {"ParticleGravity", {{"gravity", json::array({0, -40, 0})}}},
          {"ParticleDrag", {{"drag", 2.0}}},
          {"ParticleTurbulence", {{"strength", 100.0}, {"scale", 30.0}}},
          {"ParticleSolver"},
          {"ParticleOverLife", {{"name", "Alpha"}, {"ramp", "0:0.8; 0.2:1; 1:0"}}},
          {"ParticleDisplay", {{"mode", "spheres"}}}},
         0.0},
        {"rain", "Rain", "Rain falling from a plane overhead, splashing where it lands.", "sky",
         {{"ParticleEmit", {{"source", "faces"}, {"rate", 2000.0}, {"direction", "direction"}, {"directionVector", json::array({0, -1, 0})}, {"speed", 900.0},
                            {"spread", 2.0}, {"size", 0.15}, {"lifetime", 3.0}, {"color", json::array({0.7, 0.75, 0.85, 1.0})}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleSolver"},
          {"ParticleSpawnOnEvent", {{"event", "death"}, {"count", 3}, {"speed", 60.0}, {"spread", 60.0}, {"sizeScale", 0.5}, {"lifetime", 0.25}}},
          {"ParticleDisplay", {{"mode", "points"}, {"velocityScale", 0.01}}}},
         2000.0},
        {"snow", "Snow", "Snowflakes drifting down from a plane overhead, swirled by the air.", "sky",
         {{"ParticleEmit", {{"source", "faces"}, {"rate", 500.0}, {"direction", "direction"}, {"directionVector", json::array({0, -1, 0})}, {"speed", 30.0},
                            {"spread", 30.0}, {"size", 0.5}, {"sizeRandom", 0.5}, {"lifetime", 12.0}, {"color", kWhite}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity", {{"gravity", json::array({0, -100, 0})}}},
          {"ParticleDrag", {{"drag", 1.0}}},
          {"ParticleTurbulence", {{"strength", 80.0}, {"scale", 50.0}, {"speed", 0.3}}},
          {"ParticleSolver"},
          {"ParticleDisplay", {{"mode", "spheres"}}}},
         500.0},
        {"confetti", "Confetti", "A burst of tumbling confetti in every colour, fluttering down.", "sphere",
         {{"ParticleEmit", {{"source", "points"}, {"rate", 0.0}, {"burst", 500}, {"burstFrame", 2}, {"direction", "direction"}, {"speed", 800.0}, {"speedRandom", 0.5},
                            {"spread", 30.0}, {"size", 0.6}, {"lifetime", 6.0}, {"colorRandom", 1.0}, {"spin", 12.0}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleDrag", {{"drag", 2.5}}},
          {"ParticleTurbulence", {{"strength", 150.0}, {"scale", 40.0}}},
          {"ParticleSolver"},
          {"ParticleDisplay", {{"mode", "spheres"}}}},
         0.0},
        {"spray", "Spray", "A fine jet of water from a point that arcs, spreads and falls.", "sphere",
         {{"ParticleEmit", {{"source", "points"}, {"rate", 1500.0}, {"direction", "direction"}, {"directionVector", json::array({0, 1, 1})}, {"speed", 800.0},
                            {"speedRandom", 0.2}, {"spread", 8.0}, {"size", 0.3}, {"lifetime", 2.0}, {"color", json::array({0.8, 0.88, 1.0, 1.0})}}},
          {"ParticleAgeKill", {{"useGround", true}}},
          {"ParticleGravity"},
          {"ParticleDrag", {{"drag", 0.5}}},
          {"ParticleSolver"},
          {"ParticleSeparate", {{"iterations", 1}}},
          {"ParticleDisplay", {{"mode", "points"}}}},
         1500.0},
    };
    return d;
}
} // namespace

std::vector<Preset> presets()
{
    std::vector<Preset> out;
    for (const PresetDef& d : defs())
        out.push_back({d.id, d.label, d.doc});
    return out;
}

json createPreset(const std::string& id, const std::string& emitterName, const std::string& colliderName)
{
    LILA_ZONE();

    const PresetDef* def = nullptr;
    for (const PresetDef& d : defs())
        if (id == d.id)
            def = &d;
    if (!def)
        throw CommandError("particleCreate: no preset named " + id);
    std::string emitter = emitterName;
    if (emitter.empty())
    {
        if (std::string(def->emitter) == "sky")
        {
            emitter = call("polyPlane", json::array(), {{"width", 1000.0}, {"depth", 1000.0}, {"name", std::string(def->id) + "Sky"}})[0].get<std::string>();
            call("setAttr", json::array({emitter + ".translate", json::array({0, 600, 0})}));
        }
        else
        {
            emitter = call("polySphere", json::array(), {{"radius", 5.0}, {"name", std::string(def->id) + "Emitter"}})[0].get<std::string>();
            call("setAttr", json::array({emitter + ".translate", json::array({0, 100, 0})}));
        }
    }
    // Particles live in the emitter's space; the ground plane goes at the world's y = 0.
    double emitterY = 0.0;
    try
    {
        json t = call("getAttr", json::array({emitter + ".worldMatrix"}));
        if (t.is_array() && t.size() == 16)
            emitterY = t[13].get<double>();
        else if (t.is_array() && t.size() == 4 && t[3].is_array())
            emitterY = t[3][1].get<double>();
    }
    catch (const std::exception&)
    {
    }
    const std::string group = call("gnCreateGroup", json::array({std::string("Flurry_") + def->id})).get<std::string>();
    auto add = [&](const char* type) { return call("gnAddNode", json::array({group, type})).get<std::string>(); };
    auto link = [&](const std::string& from, const std::string& to) { call("gnConnect", json::array({group, from, to})); };
    const std::string in = add("SimulationInput");
    const std::string out = call("gnGroupInfo", json::array({group}))["zones"][0]["output"].get<std::string>();
    call("gnDisconnect", json::array({group, "GroupOutput.geometry"}));
    call("gnDisconnect", json::array({group, out + ".geometry"}));
    // The emitter: the mesh the modifier runs on, as the stack hands it over (deformed, skinned, morphed).
    std::string colliderSource = "GroupInput.geometry";
    if (!colliderName.empty())
    {
        const std::string info = add("ObjectInfo");
        call("gnSetValue", json::array({group, info + ".object", colliderName}));
        call("gnSetValue", json::array({group, info + ".relativeTo", "owner"}));
        colliderSource = info + ".geometry";
    }
    std::string from = in + ".geometry";
    std::string display;
    std::string emitNode;
    for (const Step& s : def->steps)
    {
        const std::string node = add(s.type);
        for (auto it = s.values.begin(); it != s.values.end(); ++it)
            call("gnSetValue", json::array({group, node + "." + it.key(), it.value()}));
        if (std::string(s.type) == "ParticleAgeKill" && s.values.value("useGround", false))
            call("gnSetValue", json::array({group, node + ".groundPoint", json::array({0.0, -emitterY, 0.0})}));
        if (std::string(s.type) == "ParticleDisplay")
        {
            display = node;
            continue;
        }
        link(from, node + ".geometry");
        from = node + ".geometry";
        if (std::string(s.type) == "ParticleEmit")
        {
            emitNode = node;
            link("GroupInput.geometry", node + ".emitter");
        }
        for (const char* socket : s.colliderInputs)
            link(colliderSource, node + "." + socket);
    }
    link(from, out + ".geometry");
    std::string result = out + ".geometry";
    if (!display.empty())
    {
        link(result, display + ".geometry");
        result = display + ".geometry";
    }
    // The emitter keeps showing beside its particles.
    const std::string join = add("JoinGeometry");
    link("GroupInput.geometry", join + ".geometry");
    link(result, join + ".geometry");
    link(join + ".geometry", "GroupOutput.geometry");
    if (!emitNode.empty())
        call("gnExposeInput", json::array({group, emitNode + ".rate", "rate"}));
    const std::string mod = call("gnApply", json::array({emitter, group})).get<std::string>();
    return {{"group", group}, {"modifier", mod}, {"emitter", emitter}, {"preset", id}};
}

void registerPresetCommands()
{
    ops::registerCommand({
        .name = "particleCreate",
        .doc = "Make a particle simulation from a preset: a Simulation zone of particle nodes applied to the emitter mesh.\n\n"
               "Presets: tears, sweatFlick, sparks, dustKick, rain, snow, confetti, spray. The emitter is the first selected mesh (a "
               "new one when none is), and a second selected mesh is the collider for presets that collide (the emitter itself "
               "otherwise). Rate is exposed on the modifier, to key or drive. Returns the group, modifier and emitter.",
        .positionalDoc = "emitter [collider]",
        .flags = {{"preset", "p", ArgType::String, "tears", "Which preset."}},
        .run = [](const Args& a) -> json {
            std::vector<std::string> objs = a.objects();
            return createPreset(a.get<std::string>("preset"), objs.empty() ? std::string() : objs[0], objs.size() > 1 ? objs[1] : std::string());
        },
    });
}
} // namespace lila::particles
