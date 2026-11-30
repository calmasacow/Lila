#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "mayacompat/Commands.h"

// The interpreter is tested on the command table alone, with commands of the tests' own.
namespace lila::mayacompat
{
void registerNodeCommands() {}
void registerAttrCommands() {}
void registerTransformCommands() {}
void registerSceneCommands() {}
void registerAnimCommands() {}
void registerRigCommands() {}
void registerGeometryCommands() {}
void registerSystemCommands() {}
} // namespace lila::mayacompat

int main(int argc, char** argv)
{
    doctest::Context ctx(argc, argv);
    return ctx.run();
}
