// Did a part move in its file, or did it only grow?
#include "recut_utils.hpp"

#include <boost/filesystem.hpp>

#include <cstdio>
#include <cstdlib>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

// Everything beyond a share of the size along an axis goes further out: a thicker base, a longer arm.
indexed_triangle_set grown(indexed_triangle_set its, int axis, double share, double by)
{
    const BoundingBoxf3 bb    = CR::used_bounding_box(its);
    const double        level = bb.min[axis] + share * bb.size()[axis];
    for (stl_vertex &v : its.vertices)
        if (v[axis] > level)
            v[axis] += float(by);
    return its;
}

indexed_triangle_set stretched(indexed_triangle_set its, int axis, double factor)
{
    const BoundingBoxf3 bb = CR::used_bounding_box(its);
    for (stl_vertex &v : its.vertices)
        v[axis] = float(bb.min[axis] + factor * (v[axis] - bb.min[axis]));
    return its;
}

} // namespace

TEST_CASE("A part that grew did not move", "[recut][moved]")
{
    // A plate with a boss, thicker by t. The boss and the top face are t higher, the bottom is where it was.
    auto plate = [](double t) { return box({ 0., 0., 0. }, { 60., 40., 20. + t }) + box({ 5., 5., 18. + t }, { 20., 23., 28. + t }); };
    for (double t : { 0.06, 0.5, 3., 20., 25. }) {
        INFO("thicker by " << t);
        CHECK_FALSE(CR::frame_shift(plate(0.), plate(t)));
        CHECK_FALSE(CR::frame_shift(plate(t), plate(0.)));
        for (const Vec3d &by : { Vec3d(0., 0., t), Vec3d(4., -7., 1.) }) {
            const auto shift = CR::frame_shift(plate(0.), moved(plate(0.), by));
            REQUIRE(shift);
            CHECK((*shift - by).norm() < 0.03);
        }
    }
    // A table: most of what faces up or down is above the base that got thicker.
    indexed_triangle_set table = box({ 0., 0., 0. }, { 30., 30., 5. }) + box({ 10., 10., 4. }, { 20., 20., 31. }) + box({ 0., 0., 30. }, { 60., 60., 34. });
    CHECK_FALSE(CR::frame_shift(table, grown(table, 2, 0.05, 2.)));
    // A thin plate that moved by its thickness: its new bottom is where the old top was.
    const indexed_triangle_set thin = box({ 0., 0., 0. }, { 60., 40., 2. }) - box({ 10., 10., -1. }, { 20., 20., 3. });
    const auto                 up   = CR::frame_shift(thin, moved(thin, { 0., 0., 2. }));
    REQUIRE(up);
    CHECK((*up - Vec3d(0., 0., 2.)).norm() < 0.03);
    // A regular pattern that moved by its pitch: most walls land where another one was.
    indexed_triangle_set towers = box({ 0., 0., 0. }, { 40., 40., 5. });
    for (int x = 0; x < 3; ++x)
        for (int y = 0; y < 3; ++y)
            towers = towers + box({ 2. + 13. * x, 2. + 13. * y, 4. }, { 12. + 13. * x, 12. + 13. * y, 25. });
    const auto pitch = CR::frame_shift(towers, moved(towers, { 13., 0., 0. }));
    REQUIRE(pitch);
    CHECK((*pitch - Vec3d(13., 0., 0.)).norm() < 0.03);
    // Thicker to both sides, or moved and longer at one end: the user is asked about both, unless the option says that
    // such a part grew.
    CR::Options grew;
    grew.moved_clear_landed = 0.8;
    for (double t : { 0.5, 1., 4. }) {
        INFO("both sides by " << t);
        const indexed_triangle_set thicker = moved(plate(2. * t), { 0., 0., -t });
        CHECK(CR::frame_shift(plate(0.), thicker));
        CHECK_FALSE(CR::frame_shift(plate(0.), thicker, grew));
        const indexed_triangle_set longer = moved(grown(plate(0.), 2, 0.5, 2.), { 0., 0., t });
        CHECK(CR::frame_shift(plate(0.), longer));
    }
    // Moved and edited: still found.
    const auto both = CR::frame_shift(plate(0.), moved(plate(0.) + box({ 50., 30., 10. }, { 58., 38., 30. }), { 0., 0., 12. }));
    REQUIRE(both);
    CHECK((*both - Vec3d(0., 0., 12.)).norm() < 0.03);
}

TEST_CASE("A thin plate that got thicker or longer on both sides is asked about", "[recut][moved][flat]")
{
    // It could as well have moved, and got thicker or longer on one side.
    const auto plate = [](const Vec3d &from, const Vec3d &to) { return box(from, to); };
    const Vec3d size = GENERATE(Vec3d(40., 30., 4.), Vec3d(100., 100., 2.), Vec3d(200., 60., 3.), Vec3d(30., 20., 15.));
    const indexed_triangle_set old = plate(Vec3d::Zero(), size);
    for (int axis = 0; axis < 3; ++axis)
        for (const double by : { 0.5, 1., 3. }) {
            const Vec3d d = by * Vec3d::Unit(axis);
            INFO(size.transpose() << ", axis " << axis << ", by " << by);
            CHECK(CR::frame_shift(old, plate(-d, size + d)));
            const auto moved_on = CR::frame_shift(old, plate(5. * d, size + 7. * d)); // moved, and longer
            CHECK(moved_on);
            // On one side only: the other side is where it was.
            CHECK_FALSE(CR::frame_shift(old, plate(Vec3d::Zero(), size + 2. * d)));
            CHECK_FALSE(CR::frame_shift(old, plate(-2. * d, size)));
            CHECK_FALSE(CR::frame_shift(old, plate(Vec3d::Zero(), size - 0.2 * d)));
        }
}

TEST_CASE("A whole part that moved and changed in another direction has moved", "[recut][moved][across]")
{
    CR::Options linked;
    linked.same_part = true;
    // What a linked part in one piece is asked about. `by`: the true move.
    auto asked = [&](const std::string &what, const indexed_triangle_set &old, const indexed_triangle_set &now, const Vec3d &by) {
        const CR::SourceChange change = CR::compare_source(old, now, linked);
        INFO(what << ", by " << by.transpose() << ", found " << change.moved.value_or(Vec3d(Vec3d::Zero())).transpose());
        CHECK(change.moved);
        if (change.moved)
            CHECK((*change.moved - by).norm() < 0.03);
    };
    const auto block = [](const Vec3d &from, const Vec3d &to) { return box(from, to); };
    // Towers on a base. With a thicker base they go up, but the part did not.
    const auto towers = [&](double thick, const Vec3d &at) {
        indexed_triangle_set out = block(at, at + Vec3d(40., 40., thick));
        for (int x = 0; x < 3; ++x)
            for (int y = 0; y < 3; ++y) {
                const Vec3d low = at + Vec3d(2. + 13. * x, 2. + 13. * y, thick);
                its_merge(out, block(low, low + Vec3d(10., 10., 20.)));
            }
        return out;
    };
    const Vec3d at(3., 5., 7.);
    for (const Vec3d &by : { Vec3d(13., 0., 0.), Vec3d(4., 0., 0.), Vec3d(-4., 0., 0.), Vec3d(50., 0., 0.), Vec3d(13., 13., 0.), Vec3d(4., 7., 0.), Vec3d(13., 8., 0.) })
        for (const double thick : { 4., 5., 6., 7. })
            asked("base " + std::to_string(thick), towers(5., at), towers(thick, at + by), by);
    for (const double thick : { 4., 6. })
        CHECK_FALSE(CR::compare_source(towers(5., at), towers(thick, at), linked).moved);

    // A plain block, wider at both sides or at one.
    const Vec3d size(40., 30., 20.);
    for (const double by : { 4., 5., 13., 50. }) {
        const Vec3d x(by, 0., 0.);
        for (const double more : { 1., 2. }) {
            const Vec3d y(0., more, 0.);
            asked("wider at both sides", block(Vec3d::Zero(), size), block(x - y, x + size + y), x);
            asked("wider at the far side", block(Vec3d::Zero(), size), block(x, x + size + y), x);
            asked("wider at the near side", block(Vec3d::Zero(), size), block(x - y, x + size), x);
            asked("narrower at both sides", block(-y, size + y), block(x, x + size), x);
        }
        // A new lug at the end where it came from, that reaches back over it.
        asked("with a lug", block(Vec3d::Zero(), size), block(x, x + size) + block({ -3., 10., 5. }, { by + 1., 16., 11. }), x);
    }
    // Along two axes, and longer on one of them by more than the move there.
    indexed_triangle_set longer = block({ 13., -2., 0. }, { 103., 98., 6. }), whole = block(Vec3d::Zero(), { 90., 90., 6. });
    for (int k = 0; k < 9; ++k) {
        const Vec3d low(5. + 30. * (k % 3), 5. + 30. * (k / 3), 6.);
        its_merge(whole, block(low, low + Vec3d(14., 14., 25.)));
        its_merge(longer, block(low + Vec3d(13., 8., 0.), low + Vec3d(27., 22., 25.)));
    }
    asked("longer on the second axis", whole, longer, Vec3d(13., 8., 0.));
}

TEST_CASE("Moves with a change, by kind of change and kind of part", "[recut][moved][kinds]")
{
    // Prints one line for each, to compare versions.
    CR::Options linked;
    linked.same_part = true;
    const auto towers = [] {
        indexed_triangle_set out = box({ 0., 0., 0. }, { 90., 90., 6. });
        for (int k = 0; k < 9; ++k) {
            const Vec3d low(8. + 30. * (k % 3), 8. + 30. * (k / 3), 6.);
            its_merge(out, box(low, low + Vec3d(14., 14., 25.)));
        }
        return out;
    };
    const std::vector<std::pair<std::string, indexed_triangle_set>> parts { { "block", box({ 0., 0., 0. }, { 40., 30., 20. }) }, { "towers", towers() },
        { "ring", moved(its_make_cylinder(30., 6., PI / 24.), Vec3d(30., 30., 0.)) - moved(its_make_cylinder(15., 20., PI / 24.), Vec3d(30., 30., -5.)) } };
    for (const auto &[name, part] : parts)
        for (const double x : { 4., 13. }) {
            const double         mid  = CR::used_bounding_box(part).center().y();
            const auto           at_front = [&](double by, double share) { return moved(grown(part, 1, share, by), { 0., -by, 0. }); };
            const Vec3d          one(x, 0., 0.), two(x, 8., 0.), tiny(x, 0.2, 0.);
            const indexed_triangle_set thicker = grown(part, 2, 0.1, 1.);
            struct Row { const char *kind; indexed_triangle_set old, now; Vec3d by; };
            const std::vector<Row> rows {
                { "A1 thicker", part, moved(thicker, one), one },
                { "A1 thinner", thicker, moved(part, one), one },
                { "A2 wider at both sides", part, moved(moved(grown(part, 1, 0.5, 4.), { 0., -2., 0. }), one), one },
                { "A3 two axes, longer on the second", part, moved(at_front(10., 0.05), two), two },
                { "A4 with a tiny second axis", part, moved(at_front(1., 0.05), tiny), tiny },
                { "A5 two axes, thicker", part, moved(thicker, two), two },
                { "A6 lug at the near end", part, moved(part, one) + box({ -3., mid - 3., 1. }, { x + 1., mid + 3., 4. }), one },
                { "A7 body at the near end", part, moved(part, one) + box({ -9., mid - 5., 0. }, { x - 2., mid + 5., 5. }), one },
            };
            for (const Row &row : rows) {
                const CR::SourceChange change = CR::compare_source(row.old, row.now, linked);
                const Vec3d            by     = change.moved.value_or(Vec3d(Vec3d::Zero()));
                std::printf("kind %-35s %-7s by %4.1f %s found %.2f %.2f %.2f off %.2f\n", row.kind, name.c_str(), x, change.moved ? "asks  " : "SILENT", by.x(), by.y(), by.z(), (by - row.by).norm());
                INFO(row.kind << ", " << name << ", by " << x << ", found " << by.transpose());
                CHECK(change.moved);
            }
        }
}

// Optional: RECUT_STLS is a folder with STL files, searched with its subfolders. Prints numbers, no names.
TEST_CASE("Moved or grown, on given files", "[recut][moved_files]")
{
    const char *root = std::getenv("RECUT_STLS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_STLS is not set\n");
        return;
    }
    const char *part  = std::getenv("RECUT_PART"); // "2/8": the third of eight parts of the work
    int         which = 0, of = 1;
    if (part)
        REQUIRE(std::sscanf(part, "%d/%d", &which, &of) == 2);
    std::vector<std::string> files;
    for (const auto &entry : boost::filesystem::recursive_directory_iterator(root))
        if (const std::string ext = entry.path().extension().string(); ext == ".stl" || ext == ".STL")
            files.push_back(entry.path().string());
    std::sort(files.begin(), files.end());
    CR::Options search; // without the rule, to see what it has to decide
    search.moved_max_stayed = 1.;
    search.moved_min_landed = 0.;
    CR::Options rule;
    if (const char *landed = std::getenv("RECUT_CLEAR_LANDED")) // to compare another Options::moved_clear_landed
        rule.moved_clear_landed = std::atof(landed);
    if (const char *share = std::getenv("RECUT_MIN_SHARE")) // and Options::moved_min_share
        rule.moved_min_share = std::atof(share);
    // RECUT_ACROSS=1: only a part that was not cut, and only those that moved and changed.
    const bool across = std::getenv("RECUT_ACROSS") != nullptr;
    rule.same_part    = across; // as for a link
    for (size_t i = size_t(which); i < files.size(); i += size_t(of)) {
        TriangleMesh mesh;
        if (!mesh.ReadSTLFile(files[i].c_str()))
            continue;
        // RECUT_FLAT=1: each part with its thinnest side pressed to 1 % of its longest one.
        const bool           flat = std::getenv("RECUT_FLAT") != nullptr;
        indexed_triangle_set old  = mesh.its;
        if (flat) {
            const Vec3d is = CR::used_bounding_box(old).size();
            int         thin;
            is.minCoeff(&thin);
            old = stretched(old, thin, std::min(1., 0.01 * is.maxCoeff() / std::max(is[thin], 1e-3)));
        }
        const Vec3d                 size = CR::used_bounding_box(old).size();
        const indexed_triangle_set &whole = old;
        auto show = [&](const char *kind, int axis, double value, const Vec3d &want, const indexed_triangle_set &now, const indexed_triangle_set *from = nullptr) {
            const indexed_triangle_set &old   = from ? *from : whole;
            if (across) {
                const CR::SourceChange is = CR::compare_source(old, now, rule);
                std::printf("%s file %zu axis %d value %.2f uncut %d off %.2f grew %d level %d\n", kind, i, axis, value, int(bool(is.moved)), is.moved ? (*is.moved - want).norm() : 0., int(bool(is.grew)), int(is.level));
                return;
            }
            const auto found = CR::frame_shift(old, now, search);
            const auto e     = found ? CR::move_evidence(old, now, *found) : CR::MoveEvidence();
            // What the rule makes of it.
            const auto asked = CR::frame_shift(old, now, rule);
            // And of a part that was not cut: it follows without a question.
            const auto uncut = CR::compare_source(old, now, rule).moved;
            std::printf("%s file %zu facets %zu axis %d value %.2f found %d right %d stayed %.3f landed %.3f ends %d asked %d right %d by %.2f size %.1f wrong %.2f uncut %d off %.2f\n", kind, i, old.indices.size(), axis, value, int(bool(found)),
                        int(found && (*found - want).norm() < 0.06), e.stayed, e.landed, int(e.ends_moved), int(bool(asked)), int(asked && (*asked - want).norm() < 0.03), asked ? asked->norm() : 0., size.norm(), asked ? (*asked - want).norm() : 0., int(bool(uncut)), uncut ? (*uncut - want).norm() : 0.);
        };
        for (int axis = 0; axis < 3; ++axis) {
            for (double by : across ? std::vector<double>() : std::vector<double> { 0.1, 0.5, 1., 2., 3., 5., 10. })
                show("moved", axis, by, by * Vec3d::Unit(axis), moved(old, by * Vec3d::Unit(axis)));
            for (double share : across ? std::vector<double>() : std::vector<double> { 0.2, 0.5, 0.8 })
                show("grown", axis, share, Vec3d::Zero(), grown(old, axis, share, 2.));
            for (double share : { 0.2, 0.5, 0.8 }) // both ends, by 1 mm each
                show("symmetric", axis, share, Vec3d::Zero(), moved(grown(old, axis, share, 2.), -Vec3d::Unit(axis)));
            for (double by : { 1., 5. }) // moved, and longer at the far or the near end
                for (double more : { 2., -2. })
                    show("moved_grown", axis, by, by * Vec3d::Unit(axis), moved(grown(old, axis, more > 0. ? 0.8 : 0.2, 2.), (by + (more > 0. ? 0. : -2.)) * Vec3d::Unit(axis)));
            show("stretched", axis, 1.03, Vec3d::Zero(), stretched(old, axis, 1.03));
            // Moved, and 1 mm longer or shorter on this or another axis, at the far or the near end.
            for (double by : { 4., 13. })
                for (int other = 0; other < 3; ++other)
                    for (bool far_end : { true, false }) {
                        const std::string          name   = std::string("across_") + "xyz"[axis] + "xyz"[other] + (far_end ? "_far" : "_low");
                        const indexed_triangle_set longer = moved(grown(old, other, far_end ? 0.8 : 0.2, 1.), (far_end ? 0. : -1.) * Vec3d::Unit(other));
                        show((name + "_longer").c_str(), axis, by, by * Vec3d::Unit(axis), moved(longer, by * Vec3d::Unit(axis)));
                        show((name + "_shorter").c_str(), axis, by, by * Vec3d::Unit(axis), moved(old, by * Vec3d::Unit(axis)), &longer);
                    }
        }
        show("moved", -1, size.norm(), Vec3d(5., -3., 2.), moved(old, { 5., -3., 2. }));
    }
}
