#pragma once

#include "core/Export.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

/** Ready-made particle simulations: each a Simulation zone of particle nodes that works as soon as it is applied. */
namespace lila::particles
{
struct Preset
{
    std::string id, label, doc;
};

LILA_SCENE_API std::vector<Preset> presets();

/**
 * Builds the preset's group and applies it to the emitter mesh (a new one when emitter is empty). collider, when given, is
 * what presets that collide hit instead of the emitter. Throws CommandError.
 */
LILA_SCENE_API nlohmann::json createPreset(const std::string& id, const std::string& emitter, const std::string& collider);

void registerPresetCommands();
} // namespace lila::particles
