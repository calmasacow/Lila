// Plume: smoke, fire and explosions.

#include "Plume.h"

#include <lila/Extension.h>

LILA_EXTENSION_EXPORT int lilaExtensionInit(lila::ext::Context& ctx)
{
    if (!plume::registerTypes(ctx))
        return 1;
    plume::registerDriver(ctx);
    plume::registerCommands(ctx);
    plume::registerDisplay(ctx);
    plume::registerUi(ctx);
    plume::registerLink(ctx);
    plume::registerGnNodes(ctx);
    return 0;
}
