// Settlement: the ground a street mesh leaves bare inside its streets' width, found with polygon booleans.

#include "SettlementCore.h"

#include <lila/Profile.h>

#include <clipper2/clipper.h>

#include <algorithm>
#include <cmath>

namespace settlement
{
namespace
{
namespace C = Clipper2Lib;

/** Clipper works in integers: tenths of a millimetre. */
constexpr double kScale = 100.0;

C::Paths64 toPaths(const std::vector<std::vector<Vec2>>& rings)
{
    C::Paths64 out;
    out.reserve(rings.size());
    for (const std::vector<Vec2>& r : rings)
    {
        if (r.size() < 3)
            continue;
        C::Path64 p;
        p.reserve(r.size());
        for (const Vec2& q : r)
            p.push_back({int64_t(std::llround(q.x * kScale)), int64_t(std::llround(q.y * kScale))});
        // Every ring counter-clockwise, so a non-zero union treats them all as solid.
        if (C::Area(p) < 0.0)
            std::reverse(p.begin(), p.end());
        out.push_back(std::move(p));
    }
    return out;
}

/**
 * The region as rings without holes: a part with a hole (covered ground inside a gap) is halved across its longer side,
 * over and over, until no piece has one, so paving a piece's outline never covers what the hole left out.
 */
void holeFree(const C::Paths64& region, double minArea, int depth, std::vector<std::vector<Vec2>>& out)
{
    bool holes = false;
    for (const C::Path64& p : region)
        holes = holes || C::Area(p) < 0.0;
    if (holes && depth < 24)
    {
        const C::Rect64 b = C::GetBounds(region);
        const bool wide = b.right - b.left >= b.bottom - b.top;
        const int64_t mid = wide ? (b.left + b.right) / 2 : (b.top + b.bottom) / 2;
        const C::Rect64 halves[2] = {wide ? C::Rect64(b.left - 1, b.top - 1, mid, b.bottom + 1) : C::Rect64(b.left - 1, b.top - 1, b.right + 1, mid),
                                     wide ? C::Rect64(mid, b.top - 1, b.right + 1, b.bottom + 1) : C::Rect64(b.left - 1, mid, b.right + 1, b.bottom + 1)};
        for (const C::Rect64& h : halves)
            holeFree(C::Intersect(region, C::Paths64{h.AsPath()}, C::FillRule::NonZero), minArea, depth + 1, out);
        return;
    }
    for (const C::Path64& raw : region)
    {
        // Collinear and repeated points would let the ear clipping that triangulates a piece cut an ear outside it.
        const C::Path64 p = C::TrimCollinear(raw);
        const double a = C::Area(p) / (kScale * kScale);
        if (p.size() < 3 || a < minArea)
            continue;
        std::vector<Vec2> r;
        r.reserve(p.size());
        for (const C::Point64& q : p)
            r.push_back({double(q.x) / kScale, double(q.y) / kScale});
        out.push_back(std::move(r));
    }
}

std::vector<std::vector<Vec2>> outers(const C::Paths64& paths, double minArea)
{
    std::vector<std::vector<Vec2>> out;
    holeFree(paths, minArea, 0, out);
    return out;
}
/** Twice the signed area of a, b, c: exact in integers (coordinates stay well under 2^31). */
int64_t turn(const C::Point64& a, const C::Point64& b, const C::Point64& c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

/**
 * Ear clipping, exact: an ear is cut only when no other corner lies in it or on its edges, so no triangle reaches past
 * the ring. Counter-clockwise in, triangles out; a ring it cannot finish (self-touching) gives what it cut so far.
 */
void earClipGap(C::Path64 ring, std::vector<std::vector<Vec2>>& out)
{
    auto vec = [](const C::Point64& q) { return Vec2(double(q.x) / kScale, double(q.y) / kScale); };
    // Slivers thinner than half a millimetre are dropped: rounding along an edge, not a crack anyone could see.
    auto keep = [&](const C::Point64& a, const C::Point64& b, const C::Point64& c) {
        const Vec2 p = vec(a), q = vec(b), r = vec(c);
        const double longest = std::max({glm::length(q - p), glm::length(r - q), glm::length(p - r)});
        if (longest > 0.0 && std::abs(cross(q - p, r - p)) / longest >= 0.05)
            out.push_back({p, q, r});
    };
    size_t guard = ring.size() * ring.size() + 8;
    while (ring.size() > 3 && guard-- > 0)
    {
        bool cut = false;
        for (size_t k = 0; k < ring.size() && !cut; ++k)
        {
            const size_t n = ring.size();
            const C::Point64 &a = ring[(k + n - 1) % n], &b = ring[k], &c = ring[(k + 1) % n];
            if (turn(a, b, c) <= 0)
                continue;
            bool blocked = false;
            for (size_t j = 0; j < n && !blocked; ++j)
            {
                if (j == k || j == (k + n - 1) % n || j == (k + 1) % n)
                    continue;
                const C::Point64& p = ring[j];
                if ((p.x == a.x && p.y == a.y) || (p.x == c.x && p.y == c.y))
                    continue;
                blocked = turn(a, b, p) >= 0 && turn(b, c, p) >= 0 && turn(c, a, p) >= 0;
            }
            if (blocked)
                continue;
            keep(a, b, c);
            ring.erase(ring.begin() + std::ptrdiff_t(k));
            cut = true;
        }
        if (!cut)
            return;
    }
    if (ring.size() == 3 && turn(ring[0], ring[1], ring[2]) > 0)
        keep(ring[0], ring[1], ring[2]);
}

/**
 * A counter-clockwise ring as triangles: convex pieces fan from a corner; a concave one is halved across its longer side
 * until its pieces are convex, and only past that depth clipped by ears.
 */
void convexFan(const C::Path64& raw, int depth, std::vector<std::vector<Vec2>>& out)
{
    const C::Path64 ring = C::TrimCollinear(raw);
    const size_t n = ring.size();
    if (n < 3)
        return;
    bool convex = true;
    for (size_t k = 0; k < n && convex; ++k)
        convex = turn(ring[k], ring[(k + 1) % n], ring[(k + 2) % n]) >= 0;
    if (convex)
    {
        for (size_t k = 1; k + 1 < n; ++k)
            earClipGap({ring[0], ring[k], ring[k + 1]}, out);
        return;
    }
    if (depth >= 12)
    {
        earClipGap(ring, out);
        return;
    }
    const C::Rect64 b = C::GetBounds(ring);
    const bool wide = b.right - b.left >= b.bottom - b.top;
    const int64_t mid = wide ? (b.left + b.right) / 2 : (b.top + b.bottom) / 2;
    const C::Rect64 halves[2] = {wide ? C::Rect64(b.left - 1, b.top - 1, mid, b.bottom + 1) : C::Rect64(b.left - 1, b.top - 1, b.right + 1, mid),
                                 wide ? C::Rect64(mid, b.top - 1, b.right + 1, b.bottom + 1) : C::Rect64(b.left - 1, mid, b.right + 1, b.bottom + 1)};
    for (const C::Rect64& h : halves)
        for (C::Path64 p : C::RectClip(h, C::Paths64{ring}))
        {
            if (C::Area(p) < 0.0)
                std::reverse(p.begin(), p.end());
            convexFan(p, depth + 1, out);
        }
}

/** Hole-free rings cut on a grid of cell, each over its own bounds. */
std::vector<std::vector<Vec2>> gridPieces(const std::vector<std::vector<Vec2>>& rings, double cell, double minArea)
{
    std::vector<std::vector<Vec2>> pieces, out;
    const int64_t step = std::max<int64_t>(1, int64_t(cell * kScale));
    for (const C::Path64& ring : toPaths(rings))
    {
        const C::Rect64 b = C::GetBounds(ring);
        if (b.right - b.left <= step && b.bottom - b.top <= step)
        {
            holeFree(C::Paths64{ring}, minArea, 0, pieces);
            continue;
        }
        for (int64_t x = b.left - ((b.left % step) + step) % step; x < b.right; x += step)
            for (int64_t y = b.top - ((b.top % step) + step) % step; y < b.bottom; y += step)
                holeFree(C::RectClip(C::Rect64(x, y, x + step, y + step), C::Paths64{ring}), minArea, 0, pieces);
    }
    // Triangles, so nothing downstream has to triangulate a concave piece.
    for (const C::Path64& p : toPaths(pieces))
        convexFan(p, 0, out);
    return out;
}
} // namespace

StreetGaps streetGaps(const std::vector<std::vector<Vec2>>& footprint, const std::vector<std::vector<Vec2>>& carriageway,
                      const std::vector<std::vector<Vec2>>& covered, double minArea, double cell)
{
    LILA_ZONE();

    const C::Paths64 foot = C::Union(toPaths(footprint), C::FillRule::NonZero);
    const C::Paths64 cover = C::Union(toPaths(covered), C::FillRule::NonZero);
    const C::Paths64 bare = C::Difference(foot, cover, C::FillRule::NonZero);
    if (bare.empty())
        return {};
    const C::Paths64 road = C::Union(toPaths(carriageway), C::FillRule::NonZero);
    StreetGaps out;
    const C::Paths64 inRoad = C::Intersect(bare, road, C::FillRule::NonZero), offRoad = C::Difference(bare, road, C::FillRule::NonZero);
    out.carriageway = outers(inRoad, minArea);
    out.sidewalk = outers(offRoad, minArea);
    out.carriagewayPieces = gridPieces(out.carriageway, cell, 0.5 * minArea);
    out.sidewalkPieces = gridPieces(out.sidewalk, cell, 0.5 * minArea);
    return out;
}
namespace
{
Polygon largestOf(const C::Paths64& pieces)
{
    const C::Path64* best = nullptr;
    double bestArea = 0.0;
    for (const C::Path64& p : pieces)
        if (const double ar = C::Area(p); ar > bestArea)
        {
            bestArea = ar;
            best = &p;
        }
    Polygon out;
    if (!best)
        return out;
    for (const C::Point64& q : C::TrimCollinear(*best))
        out.pts.push_back({double(q.x) / kScale, double(q.y) / kScale});
    return out;
}
} // namespace

Polygon largestOutside(const Polygon& a, const std::vector<std::vector<Vec2>>& cut)
{
    return largestOf(C::Difference(toPaths({a.pts}), C::Union(toPaths(cut), C::FillRule::NonZero), C::FillRule::NonZero));
}

Polygon largestInside(const Polygon& a, const Polygon& within)
{
    return largestOf(C::Intersect(toPaths({a.pts}), toPaths({within.pts}), C::FillRule::NonZero));
}
} // namespace settlement
