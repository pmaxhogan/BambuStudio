// A reload that runs out of memory changes nothing, wherever that happens.
#include "failing_memory.hpp"
#include "recut_utils.hpp"

#include <cstdio>
#include <cstdlib>
#include <new>

namespace {
thread_local bool   counting = false, always = false, refused = false;
static thread_local size_t most = 0; // bytes of one request
thread_local size_t requests = 0, refuse_at = 0;
}

void *operator new(std::size_t size)
{
    if (counting && size > most)
        most = size;
    if (counting && (++requests == refuse_at || (always && refuse_at != 0 && requests > refuse_at))) {
        refused = true;
        throw std::bad_alloc();
    }
    if (void *out = std::malloc(size == 0 ? 1 : size))
        return out;
    throw std::bad_alloc();
}
void operator delete(void *what) noexcept { std::free(what); }
void operator delete(void *what, std::size_t) noexcept { std::free(what); }

namespace RecutTest {
size_t Memory::largest() { return most; }
void Memory::start(size_t fails_at, bool lasting)
{
    most = 0;
    requests    = 0;
    refuse_at   = fails_at;
    always      = lasting;
    refused     = false;
    counting    = true;
}
size_t Memory::stop() { counting = false; return requests; }
size_t Memory::so_far() { return requests; }
void   Memory::refuse_no_more() { refuse_at = 0; }
bool   Memory::was_refused() { return refused; }
} // namespace RecutTest

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

enum class Kind { NewPart, Connector, OneConnector };

struct Case
{
    boost::filesystem::path folder { test_folder() };
    Project                 project;
    CR::SourceFiles         files;
    size_t                  prepared { 0 }, ready { 0 }; // requests until the record is stored, and until it is replaced

    explicit Case(Kind kind, bool painted = true)
    {
        project.model.set_backup_path((folder / "project").string());
        project.recipe.journal.id = "p_1";
        if (kind == Kind::NewPart) {
            // The first body gets another shape, the second one only another place, the third one stays. One is new.
            const auto file = [](double z, double y) {
                indexed_triangle_set out = box({ 0., 0., 0. }, { 20., 30., z });
                its_merge(out, box({ 30., y, 0. }, { 60., y + 10., 15. }) + box({ 30., y, 0. }, { 40., y + 25., 15. }));
                its_merge(out, box({ 80., 0., 0. }, { 87., 12., 33. }));
                return out;
            };
            ModelObject *object = project.import("part", { file(20., 0.) });
            REQUIRE(project.split(object).size() == 3);
            files["part#0.stl"] = file(24., 2.);
            its_merge(files["part#0.stl"], box({ 200., 0., 0. }, { 212., 9., 14. }));
        } else {
            ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { 60., 40., 20. }) });
            object->volumes.front()->config.set("extruder", 2);
            CR::CutCall call;
            call.C          = plane_at(Vec3d(30., 20., 10.), rotation_to(Vec3d::UnitX()));
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
            call.connectors = { connector(CutConnectorType::Plug, Vec3d(30., 34., 10.), 3., 6., 0.1) };
            if (kind == Kind::Connector)
                call.connectors.push_back(connector(CutConnectorType::Plug, Vec3d(30., 10., 10.), 3., 6., 0.1));
            CR::add_connector_volumes(*object, call.connectors, call.C);
            int op = -1;
            REQUIRE(project.cut(object, call, op).size() == 2);
            files["part#0.stl"] = box({ 0., 0., 0. }, { 60., 30., 20. });
        }
        REQUIRE(project.recorded.can_refresh);
        // All ids are lost, and somebody has said that the pieces are what they look like.
        for (ModelObject *o : project.model.objects)
            for (ModelVolume *v : o->volumes)
                if (CR::is_solid(*v))
                    v->ensure_part_guid(true);
        for (ModelObject *o : project.model.objects)
            for (ModelVolume *v : o->volumes)
                if (painted && CR::is_solid(*v))
                    for (size_t f = 0; f < v->mesh().its.indices.size(); f += 3) {
                        v->supported_facets.set_triangle_from_string(int(f), "4");
                        v->seam_facets.set_triangle_from_string(int(f), "4");
                        v->mmu_segmentation_facets.set_triangle_from_string(int(f), "4");
                        v->fuzzy_skin_facets.set_triangle_from_string(int(f), "4");
                    }
        CR::confirm_shapes(project.model, project.recipe.journal, plan());
        REQUIRE(CR::save_recipe(project.model, project.recipe).ok);
    }
    ~Case() { boost::system::error_code ec; boost::filesystem::remove_all(folder, ec); }

    CR::RefreshPlan plan() { return CR::plan_refresh(project.model, project.recipe, files); }
    // As a reload does it. Counts from the first piece on: before that nothing but the record is looked at.
    CR::ApplyResult reload(const CR::RefreshPlan &plan, size_t fails_at = 0, bool lasting = false)
    {
        bool        begun = false;
        CR::Options options;
        options.cancel = [&] {
            if (!begun) {
                begun = true;
                Memory::start(fails_at, lasting);
            }
            return false;
        };
        return CR::apply_refresh(project.model, project.recipe, plan, options, [this](const CR::Recipe &next) {
            prepared = Memory::so_far();
            Memory::refuse_no_more();
            return CR::save_recipe(project.model, next, [this] { ready = Memory::so_far(); }).ok;
        });
    }
    // False: it stopped.
    bool try_reload(const CR::RefreshPlan &plan, size_t fails_at, bool lasting)
    {
        bool ok = false;
        try {
            ok = reload(plan, fails_at, lasting).ok;
        } catch (const std::bad_alloc &) {
        }
        Memory::stop();
        return ok;
    }
    // All that a reload can change, as a text. The ids are other ones in each run.
    std::string look(bool ids, bool hulls = true) const
    {
        std::ostringstream out;
        out.precision(9);
        const auto matrix = [&out](const Transform3d &m) { for (int i = 0; i < 12; ++i) out << ' ' << (std::abs(m.matrix()(i % 3, i / 3)) < 1e-9 ? 0. : m.matrix()(i % 3, i / 3)); };
        if (ids)
            out << project.model.model_info->metadata_items.at(CR::MetadataKey) << '\n' << CR::to_json(project.recipe.journal);
        out << '\n' << project.recipe.solids.size();
        for (const ModelObject *o : project.model.objects) {
            out << '\n' << o->name << " extruder " << (o->config.has("extruder") ? o->config.extruder() : -1);
            for (const ModelInstance *i : o->instances)
                matrix(i->get_matrix());
            for (const ModelVolume *v : o->volumes) {
                out << "\n  " << v->name << ' ' << CR::content_id(v->mesh().its) << ' ' << (hulls ? CR::content_id(v->get_convex_hull().its) : "") << " extruder " << (v->config.has("extruder") ? v->config.extruder() : -1);
                matrix(v->get_matrix());
                out << ' ' << v->source.mesh_offset.transpose() << ' ' << v->source.input_file;
                for (const FacetsAnnotation *paint : { &v->supported_facets, &v->seam_facets, &v->mmu_segmentation_facets, &v->fuzzy_skin_facets }) {
                    size_t sum = paint->get_data().first.size();
                    for (bool bit : paint->get_data().second)
                        sum = sum * 31 + bit;
                    out << ' ' << sum;
                }
                if (ids)
                    out << ' ' << v->id().id << ' ' << v->part_guid();
            }
        }
        return out.str();
    }
};

} // namespace

TEST_CASE("A reload that runs out of memory changes nothing, and the next one does all of it", "[recut][store][memory]")
{
    const Kind kind    = GENERATE(Kind::NewPart, Kind::Connector, Kind::OneConnector);
    const bool lasting = GENERATE(false, true); // no memory from then on, or only once
    // RECUT_MANY_SEEDS=2: each request instead of some. Without paint, which asks for most of them.
    const bool each = many_seeds() > 1;
    INFO("kind " << int(kind) << ", lasting " << lasting);
    std::string right, right_but_hulls;
    size_t      all = 0, prepared = 0;
    {
        Case                  c(kind, !each);
        const CR::RefreshPlan plan = c.plan();
        REQUIRE(plan.can_apply());
        CHECK(plan.new_bodies.size() == size_t(kind == Kind::NewPart));
        CHECK(plan.dropped.size() == size_t(kind == Kind::NewPart ? 0 : 2));
        CHECK_FALSE(plan.has(CR::Reason::FoundByShape));
        REQUIRE(c.try_reload(plan, 0, false));
        all      = Memory::so_far();
        prepared = c.prepared;
        CHECK(c.ready > prepared);
        CHECK(all == c.ready); // none between the start of the undo step and the end
        right           = c.look(false);
        right_but_hulls = c.look(false, false);
        CHECK(c.plan().has(CR::Reason::Unchanged));
    }
    REQUIRE(prepared > 100); // otherwise nothing is counted

    std::unique_ptr<Case>          c;
    std::optional<CR::RefreshPlan> plan;
    std::string                    old;
    int                            stops = 0, wrong = 0, through = 0, no_hull = 0;
    const size_t                   step = each ? 1 : std::max<size_t>(1, prepared / 100);
    for (size_t n = 1; n <= prepared; n += n + 20 < prepared ? step : 1) {
        if (!c) {
            c = std::make_unique<Case>(kind, !each);
            plan.emplace(c->plan());
            old = c->look(true);
        }
        if (c->try_reload(*plan, n, lasting)) {
            // The convex hull goes on without the memory, and then there is none. All else is there.
            const bool all_but_hulls = c->look(false, false) == right_but_hulls;
            CHECK(all_but_hulls);
            ++through;
            no_hull += c->look(false) != right;
            c.reset();
            continue;
        }
        ++stops;
        SUCCEED(); // a sign of life for time_limit.cpp
        if (c->look(true) != old) {
            if (++wrong <= 3)
                UNSCOPED_INFO("changed by a stop at request " << n << " of " << prepared);
            c.reset();
        }
    }
    CHECK(wrong == 0);
    CHECK(stops > 80);
    std::printf("kind %d, lasting %d: %d stops and %d that came through (%d without a hull), %d requests before the record is stored\n", int(kind), int(lasting), stops, through, no_hull, int(prepared));

    // After a stop the next look at the file finds all of it again.
    c = std::make_unique<Case>(kind, !each);
    CHECK_FALSE(c->try_reload(c->plan(), prepared / 2, lasting));
    CHECK(c->reload(c->plan()).ok);
    Memory::stop();
    const bool all_of_it = c->look(false) == right;
    CHECK(all_of_it);
}

TEST_CASE("A reload that stops while its record is stored changes nothing", "[recut][store][memory]")
{
    const Kind kind   = GENERATE(Kind::NewPart, Kind::Connector, Kind::OneConnector);
    const bool inside = GENERATE(false, true); // when the undo step begins, or before
    INFO("kind " << int(kind) << ", inside " << inside);
    Case                  c(kind);
    const CR::RefreshPlan plan = c.plan();
    const std::string     old  = c.look(true);
    CHECK_THROWS_AS(CR::apply_refresh(c.project.model, c.project.recipe, plan, {}, [&](const CR::Recipe &next) {
        if (!inside)
            throw std::bad_alloc();
        return CR::save_recipe(c.project.model, next, [] { throw std::bad_alloc(); }).ok;
    }), std::bad_alloc);
    const bool untouched = c.look(true) == old;
    CHECK(untouched);
    CHECK(c.reload(plan).ok);
    Memory::stop();
    CHECK(c.plan().has(CR::Reason::Unchanged));
}
