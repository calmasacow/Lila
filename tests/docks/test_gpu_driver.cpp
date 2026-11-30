#include <doctest/doctest.h>

#include "core/Paths.h"
#include "ui/GpuDriverCheck.h"

#include <fstream>

using namespace lila::ui;
using nlohmann::json;

TEST_CASE("gpu driver: versions parse and order as Windows shows them")
{
    auto v = gpuDriver::parseVersion("31.0.101.4314");
    REQUIRE(v);
    CHECK(gpuDriver::versionText(*v) == "31.0.101.4314");
    CHECK(*gpuDriver::parseVersion("32.0.101.6556") > *v);
    CHECK_FALSE(gpuDriver::parseVersion("31.0.101"));
    CHECK_FALSE(gpuDriver::parseVersion("31.0.101.x"));
}

TEST_CASE("gpu driver: the GPU's line and how far behind it is")
{
    const json list = {{"updated", "2026-11-30"},
                       {"vendors",
                        {{"0x8086",
                          {{"name", "Intel"},
                           {"lines",
                            {{{"name", "Arc & Iris Xe"}, {"match", R"(Arc|Iris\(R\) Xe)"}, {"download", "https://a"},
                              {"releases", {{{"windows", "32.0.101.6556"}}, {{"windows", "32.0.101.6300"}}, {{"windows", "31.0.101.4314"}}}}},
                             {{"name", "Legacy"}, {"download", "https://b"}, {"releases", {{{"windows", "31.0.101.2130"}}}}}}}}}}}};
    auto xe = gpuDriver::lineFor(list, 0x8086, "Intel(R) Iris(R) Xe Graphics");
    REQUIRE(xe);
    CHECK(xe->name == "Arc & Iris Xe");
    CHECK(gpuDriver::releasesBehind(*xe, *gpuDriver::parseVersion("31.0.101.4314")) == 2);
    CHECK(gpuDriver::releasesBehind(*xe, *gpuDriver::parseVersion("32.0.101.6556")) == 0);
    auto uhd = gpuDriver::lineFor(list, 0x8086, "Intel(R) UHD Graphics 630");
    REQUIRE(uhd);
    CHECK(uhd->name == "Legacy");
    CHECK_FALSE(gpuDriver::lineFor(list, 0x10DE, "NVIDIA GeForce RTX 5080"));
}

TEST_CASE("gpu driver: the shipped list loads and every release parses")
{
    std::ifstream f(lila::paths::resourcesDir() / "gpu-drivers.json");
    REQUIRE(f);
    const json list = json::parse(f, nullptr, false);
    REQUIRE(list.is_object());
    for (const auto& [id, vendor] : list["vendors"].items())
        for (const json& line : vendor["lines"])
        {
            CAPTURE(id);
            CHECK_FALSE(line.value("download", std::string()).empty());
            for (const json& r : line["releases"])
                CHECK(gpuDriver::parseVersion(r.value("windows", std::string())));
        }
}
