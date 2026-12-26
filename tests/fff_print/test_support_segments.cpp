#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Support/SupportSegments.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "test_helpers.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

TEST_CASE("Removed support seeds are kept per object orientation", "[SupportSegments]")
{
    const Transform3d  upright = Transform3d::Identity();
    const Transform3d  turned  = Transform3d(Eigen::AngleAxisd(0.5, Vec3d::UnitZ()));
    SupportRemovalSeed a { 1.2, Vec2d(3., 4.) };
    SupportRemovalSeed b { 2.4, Vec2d(-5., 6.5) };
    SupportRemovalSeed c { 0.6, Vec2d(1., 1.) };

    std::string value = support_removals_append("", upright, a);
    value             = support_removals_append(value, turned, c);
    value             = support_removals_append(value, upright, b);

    const std::vector<SupportRemovalSeed> seeds = support_removals_for(value, upright);
    REQUIRE(seeds.size() == 2);
    CHECK(std::abs(seeds[1].print_z - 2.4) < 1e-6);
    CHECK((seeds[1].pos - b.pos).norm() < 1e-6);
    REQUIRE(support_removals_for(value, turned).size() == 1);
    // A moved object keeps its removals: only the orientation and scale count.
    Transform3d moved = upright;
    moved.translation() = Vec3d(50., 20., 0.);
    CHECK(support_removals_for(value, moved).size() == 2);

    value = support_removals_filter(value, upright, [](const SupportRemovalSeed &seed) { return seed.print_z > 2.; });
    REQUIRE(support_removals_for(value, upright).size() == 1);
    CHECK(support_removals_for(value, turned).size() == 1);
    // Unreadable text is skipped, not an error.
    CHECK(support_removals_for("garbage|m=1;x", upright).empty());
}

TEST_CASE("Removed support seeds use a decimal point in a locale whose decimal separator is a comma", "[SupportSegments]")
{
    const Transform3d upright = Transform3d::Identity();
    std::string       value;
    CommaNumericLocale comma;
    {
        CNumericLocalesSetter outer;
        if (!comma.apply())
            SKIP("no locale with a comma decimal separator is installed");
        value = support_removals_append("", upright, SupportRemovalSeed{1.25, Vec2d(3.5, -4.75)});
        const std::vector<SupportRemovalSeed> seeds = support_removals_for(value, upright);
        REQUIRE(seeds.size() == 1);
        CHECK(std::abs(seeds[0].print_z - 1.25) < 1e-6);
        CHECK((seeds[0].pos - Vec2d(3.5, -4.75)).norm() < 1e-6);
    }
    // Read back the same in the C locale, as a project saved on another machine is.
    CHECK(value.find("1.250,3.500,-4.750") != std::string::npos);
    REQUIRE(support_removals_for(value, upright).size() == 1);
}

// A trunk (0, 1) that forks into two branches (2 and 3); branch 2 forks again (4, 5).
static SupportIslandGraph small_tree()
{
    SupportIslandGraph graph;
    graph.islands.resize(6);
    auto link = [&graph](size_t below, size_t above) {
        graph.islands[above].down.push_back(below);
        graph.islands[below].up.push_back(above);
    };
    link(0, 1);
    link(1, 2);
    link(1, 3);
    link(2, 4);
    link(2, 5);
    return graph;
}

TEST_CASE("Removing a support segment removes everything it holds up", "[SupportSegments]")
{
    const SupportIslandGraph graph = small_tree();

    SECTION("the trunk takes the whole tree")
    {
        const std::vector<bool> removed = graph.removed_by({ 0 });
        for (size_t i = 0; i < removed.size(); ++i)
            CHECK(removed[i]);
    }
    SECTION("a branch takes the branches growing from it, not its sibling")
    {
        const std::vector<bool> removed = graph.removed_by({ 2 });
        CHECK_FALSE(removed[0]);
        CHECK_FALSE(removed[1]);
        CHECK(removed[2]);
        CHECK_FALSE(removed[3]);
        CHECK(removed[4]);
        CHECK(removed[5]);
    }
    SECTION("an island also resting on a kept island stays")
    {
        SupportIslandGraph joined = graph;
        // Island 5 also rests on branch 3.
        joined.islands[5].down.push_back(3);
        joined.islands[3].up.push_back(5);
        const std::vector<bool> removed = joined.removed_by({ 2 });
        CHECK(removed[4]);
        CHECK_FALSE(removed[5]);
    }
}

// A support graph made of axis-aligned rectangles, x from x0 to x1 mm and 2 mm deep, one entry per layer.
struct Rect
{
    double x0, x1;
    bool   is_interface;
};
static SupportIslandGraph rect_graph(const std::vector<std::vector<Rect>> &layers)
{
    SupportIslandGraph graph;
    for (size_t l = 0; l < layers.size(); ++l) {
        graph.layers.push_back(nullptr);
        graph.print_z.push_back(0.2 * double(l + 1));
        graph.height.push_back(0.2);
        graph.layer_begin.push_back(graph.islands.size());
        for (const Rect &r : layers[l]) {
            SupportIslandGraph::Island island;
            island.layer        = l;
            island.area         = ExPolygon(Polygon::new_scale({ { r.x0, 0. }, { r.x1, 0. }, { r.x1, 2. }, { r.x0, 2. } }));
            island.bbox         = get_extents(island.area);
            island.is_interface = r.is_interface;
            graph.islands.push_back(island);
        }
    }
    graph.layer_begin.push_back(graph.islands.size());
    for (size_t l = 1; l < layers.size(); ++l)
        for (size_t i = graph.layer_begin[l]; i < graph.layer_begin[l + 1]; ++i)
            for (size_t j = graph.layer_begin[l - 1]; j < graph.layer_begin[l]; ++j)
                if (!intersection_ex(graph.islands[i].area, graph.islands[j].area).empty()) {
                    graph.islands[i].down.push_back(j);
                    graph.islands[j].up.push_back(i);
                }
    // Segments as SupportIslandGraph::build() makes them.
    for (size_t i = 0; i < graph.islands.size(); ++i) {
        SupportIslandGraph::Island &island = graph.islands[i];
        if (island.down.size() == 1 && graph.islands[island.down.front()].up.size() == 1) {
            island.segment = graph.islands[island.down.front()].segment;
        } else {
            island.segment = graph.segments.size();
            graph.segments.emplace_back();
        }
        graph.segments[island.segment].push_back(i);
    }
    return graph;
}

static bool covers(const ExPolygons &area, double x)
{
    return std::any_of(area.begin(), area.end(), [x](const ExPolygon &e) { return e.contains(Point::new_scale(x, 1.)); });
}

TEST_CASE("Interface follows the support that meets the model", "[SupportSegments]")
{
    SECTION("a roof over two branches loses the part over the removed one")
    {
        // Branches A (0-2 mm) and B (10-12 mm), two layers each, under a two-layer roof from 0 to 12 mm.
        const SupportIslandGraph graph = rect_graph({ { { 0., 2., false }, { 10., 12., false } },
                                                      { { 0., 2., false }, { 10., 12., false } },
                                                      { { 0., 12., true } },
                                                      { { 0., 12., true } } });
        REQUIRE(graph.interface_only(graph.islands[4].segment));
        REQUIRE_FALSE(graph.interface_only(graph.islands[0].segment));
        const std::vector<bool>       removed = graph.removed_by({ 0 });
        const std::vector<ExPolygons> cut     = graph.orphaned_interface(removed);
        REQUIRE(cut.size() == 4);
        CHECK(cut[0].empty());
        CHECK(cut[1].empty());
        for (size_t l : { size_t(2), size_t(3) }) {
            INFO("layer " << l);
            CHECK(covers(cut[l], 1.));
            CHECK_FALSE(covers(cut[l], 11.));
            CHECK_FALSE(covers(cut[l], 8.));
        }
    }
    SECTION("a roof left hanging after its branch is removed goes")
    {
        // Branch A (0-2 mm) under a roof reaching to 8 mm; branch B (10-12 mm) under its own roof.
        const SupportIslandGraph graph = rect_graph({ { { 0., 2., false }, { 10., 12., false } },
                                                      { { 0., 8., true }, { 10., 12., true } } });
        const std::vector<bool>       removed = graph.removed_by({ 0 });
        // The roof rests on A alone, so it goes with A.
        CHECK(removed[2]);
        CHECK_FALSE(removed[3]);
        CHECK(graph.orphaned_interface(removed)[1].empty());
    }
    SECTION("a floor under two columns loses the part under the removed one")
    {
        // A floor from 0 to 12 mm on the model, holding columns A (0-2 mm) and B (10-12 mm).
        const SupportIslandGraph graph = rect_graph({ { { 0., 12., true } },
                                                      { { 0., 2., false }, { 10., 12., false } },
                                                      { { 0., 2., false }, { 10., 12., false } } });
        const std::vector<bool>       removed = graph.removed_by({ 1 });
        const std::vector<ExPolygons> cut     = graph.orphaned_interface(removed);
        CHECK(covers(cut[0], 1.));
        CHECK_FALSE(covers(cut[0], 11.));
    }
    SECTION("nothing removed, nothing cut")
    {
        const SupportIslandGraph graph = rect_graph({ { { 0., 2., false } }, { { 0., 6., true } } });
        for (const ExPolygons &c : graph.orphaned_interface(std::vector<bool>(graph.islands.size(), false)))
            CHECK(c.empty());
    }
}

static size_t island_count(const PrintObject &object)
{
    return SupportIslandGraph::build(object).islands.size();
}

TEST_CASE("A removed support segment is cut out of the generated support", "[SupportSegments]")
{
    const char *support_type = GENERATE("normal(auto)", "tree(auto)");
    INFO("support_type=" << support_type);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "enable_support", 1 }, { "support_type", support_type }, { "gcode_comments", 1 } });
    Print print;
    Model model;
    init_print({ TestMesh::overhang }, print, model, config);
    print.process();

    const PrintObject       &object = *print.objects().front();
    const SupportIslandGraph graph  = SupportIslandGraph::build(object);
    REQUIRE_FALSE(graph.segments.empty());
    const size_t before = graph.islands.size();

    // The segment whose removal takes the fewest islands, so some support stays.
    size_t best = 0, best_removed = before + 1;
    for (size_t s = 0; s < graph.segments.size(); ++s) {
        const std::vector<bool> removed = graph.removed_by({ graph.segments[s].front() });
        const size_t            count   = size_t(std::count(removed.begin(), removed.end(), true));
        if (count < best_removed) {
            best         = s;
            best_removed = count;
        }
    }
    const auto [print_z, pt] = graph.seed_of(best);
    const SupportRemovalSeed seed { print_z, unscaled(pt) };
    model.objects.front()->config.set_key_value("support_removed_segments",
                                                new ConfigOptionString(support_removals_append("", object.trafo(), seed)));
    print.apply(model, config);
    REQUIRE_FALSE(print.objects().front()->is_step_done(posSupportMaterial));
    print.process();

    const size_t after = island_count(*print.objects().front());
    CHECK(after < before);
    if (best_removed < before)
        CHECK(after > 0);

    // Clearing the removals brings the support back as generated.
    model.objects.front()->config.erase("support_removed_segments");
    print.apply(model, config);
    print.process();
    CHECK(island_count(*print.objects().front()) == before);
}

TEST_CASE("Support interface can't be removed by hand", "[SupportSegments]")
{
    const char *support_type = GENERATE("normal(auto)", "tree(auto)");
    INFO("support_type=" << support_type);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "enable_support", 1 }, { "support_type", support_type }, { "support_interface_top_layers", 3 } });
    Print print;
    Model model;
    init_print({ TestMesh::overhang }, print, model, config);
    print.process();

    const PrintObject       &object = *print.objects().front();
    const SupportIslandGraph graph  = SupportIslandGraph::build(object);
    REQUIRE(std::any_of(graph.islands.begin(), graph.islands.end(), [](const SupportIslandGraph::Island &i) { return i.is_interface; }));
    size_t interface_segment = graph.segments.size();
    for (size_t s = 0; s < graph.segments.size(); ++s)
        if (graph.interface_only(s))
            interface_segment = s;
    if (interface_segment == graph.segments.size())
        SKIP("this support has no segment made of interface alone");

    const size_t before      = graph.islands.size();
    const auto [print_z, pt] = graph.seed_of(interface_segment);
    model.objects.front()->config.set_key_value("support_removed_segments",
                                                new ConfigOptionString(support_removals_append("", object.trafo(), { print_z, unscaled(pt) })));
    print.apply(model, config);
    print.process();
    CHECK(island_count(*print.objects().front()) == before);
}
