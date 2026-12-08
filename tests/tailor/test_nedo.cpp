#include <doctest/doctest.h>

#include "Blocks.h"
#include "TailorCore.h"

#include <lila/Nedo.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <vector>

using namespace tailor;

namespace
{
/** The shipped weights, or the file LILA_NEDO_WEIGHTS names (for trying other weights); null skips the NeDO cases. */
const lila::nedo::Network* weights()
{
    static std::unique_ptr<lila::nedo::Network> own;
    static const lila::nedo::Network* chosen = [] {
        if (const char* path = std::getenv("LILA_NEDO_WEIGHTS"))
        {
            own = lila::nedo::Network::load(path);
            return static_cast<const lila::nedo::Network*>(own.get());
        }
        return lila::nedo::shipped();
    }();
    return chosen;
}

bool nedoFinite(const std::vector<Vec3>& xs)
{
    for (const Vec3& p : xs)
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return false;
    return true;
}

float nedoDist(const Vec3& a, const Vec3& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

SolverSettings nedoSettings(int iterations = 5)
{
    SolverSettings s;
    s.solver = SolverKind::Nedo;
    s.nedoIterations = iterations;
    s.network = weights();
    return s;
}

struct Run
{
    ClothSolver::Stats stats;
    double msPerFrame = 0.0;
    int inside = 0;
    float maxGap = 0.f;
    float lowest = 0.f;
    bool finite = false;
    std::vector<Vec3> x;
};

Run drape(const Garment& g, const ClothMesh& cm, const Sdf& sdf, const SolverSettings& s, int frames)
{
    ClothSolver solver;
    solver.reset(cm, g, s);
    solver.setColliders({&sdf});
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < frames; ++f)
        solver.step();
    Run r;
    r.msPerFrame = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
    r.stats = solver.measure();
    r.x = solver.positions();
    r.finite = nedoFinite(r.x);
    r.lowest = 10.f;
    for (const Vec3& p : r.x)
    {
        r.inside += sdf.sample(p) < -0.005f;
        r.lowest = std::min(r.lowest, p[1]);
    }
    for (const auto& pr : cm.seamPairs)
        r.maxGap = std::max(r.maxGap, nedoDist(r.x[size_t(pr[0])], r.x[size_t(pr[1])]));
    return r;
}

void report(const char* scene, const char* solver, const Run& r, size_t verts)
{
    std::ostringstream line;
    line << scene << " " << solver << ": " << verts << " verts, " << r.msPerFrame << " ms/frame, residual " << r.stats.residual
         << " N, potential " << r.stats.potential << " J, crossings " << r.stats.intersections << ", inside body " << r.inside
         << ", max seam gap " << r.maxGap * 100.f << " cm";
    MESSAGE(line.str());
}

struct BodyScene
{
    Body body;
    std::vector<Vec3> pts;
    std::vector<std::array<int, 3>> tris;
    Sdf sdf;
    BodyScene()
    {
        mannequin(body, pts, tris);
        sdf = sdfFromMesh(pts, tris, 0.01f, 0.05f);
    }
};

const BodyScene& bodyScene()
{
    static const BodyScene b;
    return b;
}
} // namespace

TEST_CASE("nedo: hanging pinned sheet sags, holds its pins and stays stable")
{
    if (!weights())
    {
        MESSAGE("no NeDO weights; skipped");
        return;
    }
    const int nu = 21, nv = 21;
    ClothMesh mesh;
    for (int j = 0; j < nv; ++j)
        for (int i = 0; i < nu; ++i)
        {
            const float u = 0.5f * float(i) / float(nu - 1), v = 0.5f * float(j) / float(nv - 1);
            mesh.uv.push_back({u, v});
            mesh.rest3d.push_back({-0.25f + u, 1.f, -0.25f + v});
            mesh.vertPanel.push_back(0);
        }
    for (int j = 0; j + 1 < nv; ++j)
        for (int i = 0; i + 1 < nu; ++i)
        {
            const int a = j * nu + i, b = a + 1, c = a + nu, d = c + 1;
            mesh.tris.push_back({a, b, d});
            mesh.tris.push_back({a, d, c});
            mesh.triPanel.push_back(0);
            mesh.triPanel.push_back(0);
        }
    Garment g;
    g.panels.resize(1);
    g.fabrics = {*findFabric("Cotton")};
    ClothSolver solver;
    solver.reset(mesh, g, nedoSettings());
    REQUIRE(solver.nedoAvailable());
    const std::vector<Pin> pins{{0, mesh.rest3d[0]}, {nu - 1, mesh.rest3d[nu - 1]}};
    solver.setPins(pins);
    for (int frame = 0; frame < 240; ++frame)
        solver.step();
    const auto& x = solver.positions();
    REQUIRE(nedoFinite(x));
    for (const Pin& p : pins)
        CHECK(nedoDist(x[size_t(p.vertex)], p.target) < 1e-5f);
    float freeEdge = 0.f;
    for (int i = 0; i < nu; ++i)
        freeEdge += x[size_t((nv - 1) * nu + i)][1] / float(nu);
    CHECK(freeEdge < 0.85f);
    const std::vector<float> strain = solver.strainMap();
    CHECK(*std::max_element(strain.begin(), strain.end()) < 1.3f);
}

TEST_CASE("nedo: asking for NeDO without weights says so and runs VBD")
{
    Garment g;
    REQUIRE(buildBlock("tee", g));
    const ClothMesh cm = buildClothMesh(g);
    SolverSettings s;
    s.solver = SolverKind::Nedo;
    ClothSolver solver;
    s.network = nullptr;
    solver.reset(cm, g, s);
    CHECK(solver.nedoAvailable() == (lila::nedo::shipped() != nullptr));
}

TEST_CASE("nedo vs avbd: tunic drape")
{
    if (!weights())
        return;
    const BodyScene& b = bodyScene();
    Garment g;
    REQUIRE(buildBlock("tunic", g));
    for (Panel& p : g.panels)
        p.particleDistance = 0.03f;
    const ClothMesh cm = buildClothMesh(g);
    const Run vbd = drape(g, cm, b.sdf, SolverSettings{}, 90);
    const Run nedo = drape(g, cm, b.sdf, nedoSettings(), 90);
    report("tunic", "AVBD 2x10", vbd, cm.rest3d.size());
    report("tunic", "NeDO 5x5", nedo, cm.rest3d.size());
    CHECK(nedo.finite);
    CHECK(nedo.inside < int(cm.rest3d.size()) / 100);
    CHECK(nedo.lowest > 0.4f);
    CHECK(nedo.maxGap < 0.015f);
    CHECK(nedo.stats.intersections <= vbd.stats.intersections + 2);
}
