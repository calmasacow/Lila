#include <doctest/doctest.h>

#include "Blocks.h"
#include "ClothGpu.h"
#include "TailorCore.h"

#include "render/Renderer.h"

#include <lila/Nedo.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>

using namespace tailor;

namespace
{
bool nedoGpuReady()
{
    auto& r = lila::render::Renderer::get();
    if (!(r.running() || r.start()))
    {
        MESSAGE("no GPU for Tailor GPU tests");
        return false;
    }
    return true;
}

/** The shipped weights, or the file LILA_NEDO_WEIGHTS names; null skips. */
const lila::nedo::Network* nedoWeights()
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

float nedoGap(const Vec3& a, const Vec3& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

struct NedoBody
{
    std::vector<Vec3> pts;
    std::vector<std::array<int, 3>> tris;
    Sdf sdf;
    NedoBody()
    {
        mannequin(Body{}, pts, tris);
        sdf = sdfFromMesh(pts, tris, 0.01f, 0.05f);
    }
};
} // namespace

TEST_CASE("gpu nedo: tunic drape matches the CPU mirror and repeats exactly")
{
    if (!nedoGpuReady() || !nedoWeights())
        return;
    const NedoBody body;
    Garment g;
    REQUIRE(buildBlock("tunic", g));
    for (Panel& p : g.panels)
        p.particleDistance = 0.03f;
    const ClothMesh cm = buildClothMesh(g);
    SolverSettings s;
    s.solver = SolverKind::Nedo;
    s.network = nedoWeights();

    // A short solve must match the mirror to float rounding. Rounding differs in exp, tanh and fused multiply-adds, and
    // the optimizer amplifies it over many iterations, so the long run is only checked for repeating exactly.
    for (const int frames : {1, 30})
    {
        s.nedoSubsteps = frames == 1 ? 1 : 5;
        s.nedoIterations = frames == 1 ? 2 : 5;
        ClothSolver cpu;
        cpu.reset(cm, g, s);
        cpu.setColliders({&body.sdf});
        std::vector<std::vector<Vec3>> runs;
        double ms = 0.0;
        for (int run = 0; run < 2; ++run)
        {
            ClothGpu gpu;
            std::string err;
            REQUIRE_MESSAGE(gpu.reset(cm, g, s, &err), err);
            CHECK(gpu.nedoActive());
            gpu.setColliders({&body.sdf});
            const auto t0 = std::chrono::steady_clock::now();
            for (int f = 0; f < frames; ++f)
                REQUIRE_MESSAGE(gpu.step(&err), err);
            ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
            runs.push_back(gpu.positions());
        }
        for (int f = 0; f < frames; ++f)
            cpu.step();
        REQUIRE(runs[0].size() == cpu.positions().size());
        float same = 0.f, mirror = 0.f;
        for (size_t i = 0; i < runs[0].size(); ++i)
        {
            same = std::max(same, nedoGap(runs[0][i], runs[1][i]));
            mirror = std::max(mirror, nedoGap(runs[0][i], cpu.positions()[i]));
        }
        MESSAGE("tunic " << cm.rest3d.size() << " verts, " << frames << " frames: GPU NeDO " << ms
                         << " ms/frame, max GPU-CPU gap " << mirror * 1000.f << " mm, run-to-run " << same);
        CHECK(same == 0.f);
        if (frames == 1)
            CHECK(mirror < 1e-5f);
    }
}

TEST_CASE("gpu nedo: hanging pinned sheet holds its pins exactly")
{
    if (!nedoGpuReady() || !nedoWeights())
        return;
    ClothMesh m;
    const int nu = 21, nv = 21;
    for (int j = 0; j < nv; ++j)
        for (int i = 0; i < nu; ++i)
        {
            const float u = 0.5f * float(i) / float(nu - 1), v = 0.5f * float(j) / float(nv - 1);
            m.uv.push_back({u, v});
            m.rest3d.push_back({-0.25f + u, 1.f, -0.25f + v});
            m.vertPanel.push_back(0);
        }
    for (int j = 0; j + 1 < nv; ++j)
        for (int i = 0; i + 1 < nu; ++i)
        {
            const int a = j * nu + i;
            m.tris.push_back({a, a + 1, a + nu + 1});
            m.tris.push_back({a, a + nu + 1, a + nu});
            m.triPanel.push_back(0);
            m.triPanel.push_back(0);
        }
    Garment g;
    g.panels.resize(1);
    SolverSettings s;
    s.solver = SolverKind::Nedo;
    s.network = nedoWeights();
    ClothGpu gpu;
    std::string err;
    REQUIRE_MESSAGE(gpu.reset(m, g, s, &err), err);
    const std::vector<Pin> pins{{0, m.rest3d[0]}, {nu - 1, m.rest3d[nu - 1]}};
    gpu.setPins(pins);
    for (int f = 0; f < 120; ++f)
        REQUIRE_MESSAGE(gpu.step(&err), err);
    for (const Pin& p : pins)
        CHECK(nedoGap(gpu.positions()[size_t(p.vertex)], p.target) < 1e-6f);
    float freeEdge = 0.f;
    for (int i = 0; i < nu; ++i)
        freeEdge += gpu.positions()[size_t((nv - 1) * nu + i)][1] / float(nu);
    CHECK(freeEdge < 0.85f);
}

TEST_CASE("perf: gpu nedo vs avbd" * doctest::skip())
{
    // Run under the perf lock with an idle GPU: lila_tailor_gpu_tests --test-case="perf: gpu nedo*" --no-skip
    if (!nedoGpuReady() || !nedoWeights())
        return;
    const NedoBody body;
    for (const char* block : {"tunic", "onesie", "cloakTunicBelt"})
    {
        Garment g;
        REQUIRE(buildBlock(block, g));
        const ClothMesh cm = buildClothMesh(g);
        for (int solver = 0; solver < 3; ++solver)
        {
            SolverSettings s;
            s.floorY = 0.f;
            if (solver > 0)
            {
                s.solver = SolverKind::Nedo;
                s.network = nedoWeights();
                s.nedoIterations = solver == 1 ? 5 : 20;
            }
            ClothGpu gpu;
            std::string err;
            REQUIRE_MESSAGE(gpu.reset(cm, g, s, &err), err);
            gpu.setColliders({&body.sdf});
            for (int f = 0; f < 10; ++f)
                REQUIRE(gpu.step(&err));
            const int frames = 60;
            const auto t0 = std::chrono::steady_clock::now();
            for (int f = 0; f < frames; ++f)
                REQUIRE(gpu.step(&err));
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
            // Run on to the CPU drape tests' frame counts, then measure what the positions alone show.
            const int total = std::string(block) == "tunic" ? 90 : std::string(block) == "onesie" ? 200 : 120;
            for (int f = 10 + frames; f < total; ++f)
                REQUIRE(gpu.step(&err));
            const auto& x = gpu.positions();
            int inside = 0;
            for (const Vec3& p : x)
                inside += body.sdf.sample(p) < -0.005f;
            float gap = 0.f;
            for (const auto& pr : cm.seamPairs)
                gap = std::max(gap, nedoGap(x[size_t(pr[0])], x[size_t(pr[1])]));
            const char* name = solver == 0 ? "AVBD 2x10" : solver == 1 ? "NeDO 5x5" : "NeDO 5x20";
            MESSAGE(std::string(block) << " " << cm.rest3d.size() << " verts, " << std::string(name) << ": " << ms << " ms/frame, inside body " << inside
                          << " after " << std::max(total, 10 + frames) << " frames, max seam gap " << gap * 100.f << " cm");
        }
    }
}
