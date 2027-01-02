#include <catch2/catch.hpp>

#include "onslicer/shell/UpdateNotice.hpp"

using namespace Onslicer;

static bool says(const UpdateNotice::Notice &notice, int count, bool open_project) { return notice.count == count && notice.open_project == open_project; }

TEST_CASE("Updates of linked parts are told once", "[notice]")
{
    UpdateNotice notice;
    CHECK(says(notice.counted(0, {}), 0, false));
    CHECK(says(notice.counted(2, { { "/a.3mf", 2 } }), 2, false));
    CHECK(says(notice.counted(2, { { "/a.3mf", 2 } }), 0, false));
    CHECK(notice.total() == 2);

    // Opening the project that has all of them is no news, neither is coming back to it.
    CHECK(says(notice.opened("/a.3mf"), 0, false));
    CHECK(says(notice.opened(""), 0, false));
    CHECK(says(notice.opened("/b.3mf"), 0, false));
    CHECK(says(notice.opened("/a.3mf"), 0, false));

    // One more part in the open project counts for that project, and not twice.
    CHECK(says(notice.counted(3, { { "/a.3mf", 3 } }), 3, true));
    CHECK(says(notice.opened("/b.3mf"), 0, false));
    CHECK(says(notice.opened("/a.3mf"), 0, false));
    // One more elsewhere. The number for that project is not the total that was told, so opening it tells it.
    CHECK(says(notice.counted(4, { { "/a.3mf", 3 }, { "/b.3mf", 1 } }), 4, false));
    CHECK(says(notice.opened("/b.3mf"), 1, true));
    CHECK(says(notice.opened("/a.3mf"), 0, false));
    CHECK(says(notice.opened("/b.3mf"), 0, false));
    // Updated: silence, and the next new version is told again.
    CHECK(says(notice.counted(1, { { "/b.3mf", 1 } }), 0, false));
    CHECK(says(notice.counted(2, { { "/a.3mf", 1 }, { "/b.3mf", 1 } }), 2, false));
    CHECK(says(notice.opened("/a.3mf"), 1, true));
}

TEST_CASE("Another number of newer parts for a project is told when it is opened", "[notice]")
{
    UpdateNotice notice;
    CHECK(says(notice.counted(3, { { "/a.3mf", 3 } }), 3, false));
    CHECK(says(notice.counted(2, { { "/a.3mf", 2 } }), 0, false));
    CHECK(says(notice.opened("/a.3mf"), 2, true));
    CHECK(says(notice.opened(""), 0, false));
    CHECK(says(notice.opened("/a.3mf"), 0, false));
}
