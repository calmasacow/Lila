#include <doctest/doctest.h>

#include "geo/Coplanar.h"
#include "geo/Primitives.h"

using namespace lila::geo;

namespace
{
Mesh moved(Mesh m, glm::dvec3 by)
{
    for (Index p = 0; p < m.pointCapacity(); ++p)
        if (m.pointValid(p))
            m.setPosition(p, m.position(p) + by);
    return m;
}
} // namespace

TEST_CASE("coplanar: two boxes flush on one face overlap there, and moving one apart clears it")
{
    // 1 m cubes, the second shifted half a metre along x: their top, bottom, front and back faces share planes.
    Mesh m = makeCube({});
    m.append(moved(makeCube({}), {50.0, 0.0, 0.0}));
    const std::vector<CoplanarOverlap> found = coplanarOverlaps(m);
    CHECK(found.size() >= 4);
    for (const CoplanarOverlap& o : found)
        CHECK(o.shellA != o.shellB);
    CHECK(separateCoplanar(m, 0.1) >= 1);
    CHECK(coplanarOverlaps(m).empty());
}

TEST_CASE("coplanar: a box's own faces and faces back to back don't count")
{
    Mesh m = makeCube({});
    CHECK(coplanarOverlaps(m).empty());
    // A second cube touching the first face to face: those two faces face opposite ways.
    m.append(moved(makeCube({}), {100.0, 0.0, 0.0}));
    CHECK(coplanarOverlaps(m).empty());
}
