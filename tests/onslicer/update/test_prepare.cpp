// What an update leaves behind when it does not get ready, and what the app and the helper tell each other by files. No
// case here starts the helper.
#include <catch2/catch.hpp>

#include "test_utils.hpp"
#include "../handoff/log_text.hpp"
#include "onslicer/update/FileList.hpp"

#include <boost/asio.hpp>

#include <chrono>
#include <stdexcept>

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

namespace {

struct NoStdException {};

// The clock of the marks in tried.txt, in the same whole seconds.
long long clock_in_seconds() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

// Each real rename of a test waits until no other program holds the folder.
const Rename when_free = [](const fs::path &from, const fs::path &to, std::error_code &ec) { rename_when_free(from, to, ec); };

#ifdef _WIN32
const char HELPER_PLACE[] = "onslicer-updater.exe";
#elif defined(__APPLE__)
const char HELPER_PLACE[] = "Contents/MacOS/onslicer-updater";
#else
const char HELPER_PLACE[] = "onslicer-updater";
#endif

} // namespace

TEST_CASE("An update that ends by an exception leaves no folder", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    // Takes the connection and never answers, so that the download asks whether it should go on.
    boost::asio::io_context        io;
    boost::asio::ip::tcp::acceptor silent(io, { boost::asio::ip::address_v4::loopback(), 0 });
    const std::string              address = "http://127.0.0.1:" + std::to_string(silent.local_endpoint().port()) + "/";
    const Feed                     feed{ address + "m.json", address, true };
    const Release                  release{ 12, "1", "t", "", "", "", address + "p.zip", 1, "" };
    bool                           was_there = false;
    CHECK_THROWS_AS(prepare_update(feed, release, app, [&](uint64_t, uint64_t) -> bool { was_there = fs::exists(state); throw std::runtime_error("no memory"); }, error), std::runtime_error);
    CHECK(was_there);
    CHECK_FALSE(fs::exists(state));
    CHECK_THROWS_AS(prepare_update(feed, release, app, [](uint64_t, uint64_t) -> bool { throw NoStdException(); }, error), NoStdException);
    CHECK_FALSE(fs::exists(state));
}

TEST_CASE("A note for the next start that cannot be written is logged", "[update][prepare]")
{
    TempFolder temp;
    LogText    log;
    SwapPlan   plan;
    plan.state = temp.path / "missing";
    CHECK_FALSE(leave_to_helper(plan, [] { return std::string("another window of the app was open"); }));
    CHECK(log.has("the note for the next start failed: "));
}

TEST_CASE("The sign of life for the helper is written again when it did not work", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    bool           said = false;
    CHECK(report_started(app, 7, &said).empty());
    CHECK(said); // nobody waits
    CHECK(report_started({}, 7, &said).empty());
    CHECK_FALSE(said); // not known where
    REQUIRE(prepare_state_folder(state, error));
    fs::create_directory(state / STARTED_FILE); // in the way
    CHECK(report_started(app, 7, &said).empty());
    CHECK_FALSE(said);
    fs::remove(state / STARTED_FILE);
    CHECK(report_started(app, 7, &said).empty());
    CHECK(said);
    CHECK(read_file(state / STARTED_FILE) == "7\n");
    SwapPlan plan;
    plan.state = state;
    REQUIRE(give_up(plan, "a reason"));
    CHECK(report_started(app, 7, &said) == "a reason");
    CHECK(said);
}

TEST_CASE("Only what an exchange leaves shows that there was an update", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    fs::create_directories(app);
    fs::create_directories(temp.path / "App2");
    CHECK_FALSE(was_updated({}, 7));
    CHECK_FALSE(was_updated(app, 7));
    REQUIRE(prepare_state_folder(state, error));
    claim_state_folder(app);
    CHECK_FALSE(was_updated(app, 7));
    remember_previous(app, 7); // the next version is ready, and build 7 still runs
    CHECK_FALSE(was_updated(app, 7));
    CHECK(was_updated(app, 8));
    write_file(state / RESULT_FILE, "failed: a reason\n");
    CHECK(was_updated(app, 7));
    CHECK_FALSE(was_updated(temp.path / "App2", 7)); // it is the folder of the other copy
}

TEST_CASE("An update that does not get ready keeps the version from before", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), kept = state / "new" / "App";
    std::string    error;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    claim_state_folder(app);
    write_file(kept / "who", "the version before");
    remember_previous(app, build_number() + 1);
    REQUIRE(plan_to_go_back(app, build_number()));

    boost::asio::io_context        io;
    boost::asio::ip::tcp::acceptor silent(io, { boost::asio::ip::address_v4::loopback(), 0 });
    const std::string              address = "http://127.0.0.1:" + std::to_string(silent.local_endpoint().port()) + "/", nobody = "http://127.0.0.1:1/";
    const auto                     prepare = [&](const std::string &from, const Progress &progress) {
        return prepare_update({ from + "m.json", from, true }, { build_number() + 2, "1", "t", "", "", "", from + "p.zip", 1, "" }, app, progress, error);
    };
    SECTION("the download fails") { CHECK_FALSE(prepare(nobody, {})); }
    SECTION("the user stops it") { CHECK_FALSE(prepare(address, [](uint64_t, uint64_t) { return false; })); }
    SECTION("something unexpected") { CHECK_THROWS_AS(prepare(address, [](uint64_t, uint64_t) -> bool { throw NoStdException(); }), NoStdException); }
    CHECK(read_file(kept / "who") == "the version before");
    const std::optional<SwapPlan> back = plan_to_go_back(app, build_number());
    REQUIRE(back);
    CHECK(back->build == build_number() + 1);
    CHECK(back->fresh == kept);
    CHECK_FALSE(fs::exists(state / "next"));
    CHECK_FALSE(fs::exists(state / "package.zip"));
}

TEST_CASE("A count of the sessions that cannot be read does not remove the version from before", "[update][prepare][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "who", "the version before");
    CHECK(session_lasted(app, 2)); // no count: nothing is kept for it
    write_file(state / "previous.txt", "");
    CHECK_FALSE(session_lasted(app, 2));
    write_file(state / "previous.txt", "1 0");
    CHECK_FALSE(session_lasted(app, 2));
    write_file(state / "previous.txt", "1 0 1 2\n");
    CHECK(session_lasted(app, 2));
}

// Somebody can put another build in the app's place by hand while a version from before is still kept.
TEST_CASE("Only its own starts and sessions count for a build", "[update][prepare][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "who", "the version before");
    REQUIRE(remember_previous(app, 10));
    SECTION("two starts of another build ended early")
    {
        CHECK(session_started(app, 11) == 0);
        CHECK(session_started(app, 11) == 0);
        // The way back is there for build 12, too, and is offered after two early ends of its own.
        CHECK(plan_to_go_back(app, 12));
        CHECK(session_started(app, 12) == 0);
        CHECK(session_started(app, 12) == 0);
        CHECK(session_started(app, 12) == 10);
        // Build 11 is back, and begins again.
        CHECK(session_started(app, 11) == 0);
    }
    SECTION("a session of another build lasted")
    {
        CHECK_FALSE(session_lasted(app, 11));
        CHECK_FALSE(session_lasted(app, 12)); // the version from before stays
        CHECK(session_lasted(app, 12));
    }
    SECTION("the end of a session takes nothing from the count of another build")
    {
        CHECK(session_started(app, 11) == 0);
        CHECK(session_started(app, 11) == 0);
        session_ended(app, 12);
        CHECK(session_started(app, 11) == 10);
    }
    SECTION("it is not known whose count it is")
    {
        write_file(state / "previous.txt", "10 2 1\n");
        CHECK(session_started(app, 11) == 0);
        CHECK_FALSE(session_lasted(app, 11));
        CHECK(session_lasted(app, 11));
    }
}

TEST_CASE("A session that cannot be counted is counted later, and the last count stays", "[update][prepare][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), count = state / "previous.txt", in_the_way = state / "previous.new";
    std::string    error;
    bool           counted = false;
    REQUIRE(prepare_state_folder(state, error));
    REQUIRE(remember_previous(app, 1));
    CHECK_FALSE(session_lasted(app, 2, &counted));
    CHECK(counted);
    CHECK(read_file(count) == "1 0 1 2\n");
    fs::create_directory(in_the_way); // like a full disk: the count cannot be written
    CHECK_FALSE(remember_previous(app, 3));
    CHECK_FALSE(session_lasted(app, 2, &counted));
    CHECK_FALSE(counted);
    CHECK(session_started(app, 2) == 0);
    CHECK(read_file(count) == "1 0 1 2\n");
    fs::remove(in_the_way);
    CHECK(session_lasted(app, 2, &counted));
    CHECK(counted);
}

TEST_CASE("The version from before is replaced in the last step only", "[update][prepare][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), place = state / "new" / "App", next = state / "next" / "new" / "App";
    std::string    error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(place / "who", "the version before");
    REQUIRE(remember_previous(app, build_number() + 1));
    write_file(next / "who", "the next version");
    SwapPlan plan;
    plan.build     = build_number() + 2;
    plan.installed = app;
    plan.state     = state;
    plan.fresh     = next;
    const auto as_it_was = [&] {
        CHECK(read_file(place / "who") == "the version before");
        CHECK(plan_to_go_back(app, build_number()));
        CHECK(plan.fresh == next);
        CHECK_FALSE(fs::exists(state / "old"));
    };
    as_it_was();
    SECTION("it works")
    {
        REQUIRE(use_update(plan, error));
        CHECK(error.empty());
        CHECK(plan.fresh == place);
        CHECK(read_file(place / "who") == "the next version");
        CHECK(files_in(state / "new") == 1); // the helper looks in there
        CHECK_FALSE(plan_to_go_back(app, build_number())); // it is not the version from before
        CHECK(plan_to_go_back(app, build_number() + 2));
        remove_state_folder(state);
        CHECK_FALSE(fs::exists(state));
    }
    SECTION("another program holds a file for a moment")
    {
        int tries   = 0;
        plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
            if (++tries % 3) ec = std::make_error_code(std::errc::permission_denied);
            else rename_when_free(from, to, ec);
        };
        REQUIRE(use_update(plan, error));
        CHECK(tries == 6); // two moves
        CHECK(read_file(place / "who") == "the next version");
    }
    SECTION("another program holds a file for long")
    {
        plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
            if (from == next.parent_path()) ec = std::make_error_code(std::errc::permission_denied);
            else rename_when_free(from, to, ec);
        };
        CHECK_FALSE(use_update(plan, error));
        CHECK(error.find(std::make_error_code(std::errc::permission_denied).message()) != std::string::npos); // for the log
        as_it_was();
    }
    SECTION("the build that runs cannot be written down")
    {
        fs::create_directory(state / "previous.new");
        CHECK_FALSE(use_update(plan, error));
        CHECK(error.find("the build that runs could not be written down") != std::string::npos);
        as_it_was();
        CHECK(read_file(next / "who") == "the next version");
    }
    SECTION("the prepared version is gone")
    {
        fs::remove_all(state / "next");
        CHECK_FALSE(use_update(plan, error));
        as_it_was();
    }
    SECTION("it is not used after all")
    {
        drop_update(app, state);
        CHECK_FALSE(fs::exists(state / "next"));
        as_it_was();
    }
    SECTION("the way back replaces nothing")
    {
        plan.way_back = true;
        CHECK(use_update(plan, error));
        as_it_was();
    }
}

TEST_CASE("The name of the copy that uses the folder is changed in one step", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", other = temp.path / "App2", state = state_folder(app);
    std::string    error;
    fs::create_directories(app);
    fs::create_directories(file_list_in(other).parent_path());
    write_file(other / HELPER_PLACE, "program");
    REQUIRE(write_file_list(other, error));
    REQUIRE(prepare_state_folder(state, error));
    claim_state_folder(app);
    write_file(state / "new" / "App" / "who", "the version before");
    REQUIRE(remember_previous(app, 1));
    rename_when_free(app, temp.path / "App3"); // so the other copy may use the folder
    fs::create_directory(state / "app.new"); // like a full disk: the name cannot be written
    CHECK_FALSE(prepare_way_back(other, 2, error));
    CHECK_FALSE(error.empty());
    CHECK(read_file(state / "app.txt") == "App\n");
    fs::remove(state / "app.new");
    CHECK(prepare_way_back(other, 2, error));
    CHECK(read_file(state / "app.txt") == "App2\n");
    CHECK(claim_state_folder(other)); // it is there already
}

TEST_CASE("Without a version from before, an update that is not used leaves nothing", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "next" / "new" / "App" / "who", "the next version");
    SwapPlan plan;
    plan.installed = app;
    plan.state     = state;
    plan.fresh     = state / "next" / "new" / "App";
    SECTION("used") { CHECK(use_update(plan, error)); CHECK(plan.fresh == state / "new" / "App"); }
    SECTION("not used") { drop_update(app, state); CHECK_FALSE(fs::exists(state)); }
}

TEST_CASE("The sign of life at the end of the app leaves the reason of a failed update for the next start", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    CHECK_FALSE(tell_helper({}, 7));
    CHECK(tell_helper(app, 7));
    CHECK_FALSE(fs::exists(state));
    REQUIRE(prepare_state_folder(state, error));
    CHECK(tell_helper(app, 7));
    CHECK(read_file(state / STARTED_FILE) == "7\n");
    write_file(state / RESULT_FILE, "failed: a reason\n");
    CHECK(tell_helper(app, 7));
    CHECK(report_started(app, 7) == "a reason");
    CHECK(report_started(app, 7).empty());
}

TEST_CASE("A folder with a version from before is only used when the updater made it", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), kept = state / "new" / "App";
    std::string    error;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    write_file(kept / "who", "the version before");
    REQUIRE(remember_previous(app, build_number() + 1));
    const std::string nobody = "http://127.0.0.1:1/";
    const auto        prepare = [&] { return prepare_update({ nobody + "m.json", nobody, true }, { build_number() + 2, "1", "t", "", "", "", nobody + "p.zip", 1, "" }, app, {}, error); };
    SECTION("made by something else")
    {
        fs::remove(state / "onslicer-update.txt");
        write_file(state / "next" / "file", "not ours");
        CHECK_FALSE(prepare());
        CHECK(error.find("is in the way") != std::string::npos);
        CHECK(fs::exists(state / "next" / "file"));
        drop_update(app, state);
        CHECK(fs::exists(state / "next" / "file"));
    }
#ifndef _WIN32
    SECTION("others can write in it")
    {
        fs::permissions(state, fs::perms::all);
        CHECK_FALSE(prepare());
        CHECK((fs::status(state).permissions() == fs::perms::owner_all));
    }
#endif
    CHECK(read_file(kept / "who") == "the version before");
}

TEST_CASE("The text beside the app goes when an app from that place says that it is up", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", note = temp.path / "App - where is it.txt";
    write_file(note, "Your version from before is in this folder: ...");
    CHECK(tell_helper(app, 7));
    CHECK(fs::exists(note)); // there is no app
    fs::create_directory(app);
    CHECK(tell_helper(app, 7)); // also when the app quits before its first check
    CHECK_FALSE(fs::exists(note));
}

TEST_CASE("After a No the question about the way back comes only after two more early ends", "[update][prepare][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "who", "the version before");
    REQUIRE(remember_previous(app, 10));
    if (GENERATE(false, true)) write_file(state / "previous.txt", "10 7 0 11\n"); // a version before this rule has counted on
    for (int i = 0; i < 4; ++i) session_started(app, 11); // the question did not come, for example because of another window
    CHECK(session_started(app, 11) == 10);
    session_ended(app, 11); // No
    session_ended(app, 11);
    SECTION("this session ends in good order")
    {
        session_ended(app, 11);
        CHECK(session_started(app, 11) == 0);
        CHECK(session_started(app, 11) == 0);
        CHECK(session_started(app, 11) == 10);
    }
    SECTION("this session ends early, too")
    {
        CHECK(session_started(app, 11) == 0);
        CHECK(session_started(app, 11) == 10);
    }
}

// The app is stopped, or the helper does not do its part. The next session finds out.
TEST_CASE("The version from before is offered again when the update was not installed", "[update][prepare][sessions]")
{
    struct Killed {};
    TempFolder     temp;
    const int      running = build_number(), before = running + 1, newer = running + 2;
    const fs::path app = temp.path / "App", state = state_folder(app), place = state / "new" / "App", next = state / "next" / "new" / "App";
    std::string    error, count = std::to_string(before) + " 2 1 " + std::to_string(running) + "\n";
    REQUIRE(prepare_state_folder(state, error));
    write_file(place / "who", "the version before");
    write_file(next / "who", "the next version");
    write_file(state / "previous.txt", count);
    SwapPlan plan;
    plan.build     = newer;
    plan.installed = app;
    plan.state     = state;
    plan.fresh     = next;
    plan.rename    = when_free; // some sections have their own
    int        moves = 0;
    const auto is_back = [&](int own_build) {
        CHECK_FALSE(plan_to_go_back(app, own_build)); // not while something else is in its place
        REQUIRE(settle_update(app, own_build, when_free));
        const std::optional<SwapPlan> back = plan_to_go_back(app, own_build);
        REQUIRE(back);
        CHECK(back->build == before);
        CHECK(read_file(back->fresh / "who") == "the version before");
        CHECK(read_file(state / "previous.txt") == count);
        CHECK(settle_update(app, own_build)); // nothing more to do
        CHECK(read_file(place / "who") == "the version before");
        if (own_build == running) drop_update(app, state);
        else clear_next(state);
        CHECK_FALSE(fs::exists(state / "next"));
        CHECK_FALSE(fs::exists(state / "old.txt"));
        CHECK(plan_to_go_back(app, own_build));
    };
    SECTION("stopped before the first move")
    {
        plan.rename = [&](const fs::path &, const fs::path &, std::error_code &) { throw Killed(); };
        CHECK_THROWS_AS(use_update(plan, error), Killed);
        CHECK(settle_update(app, running));
        CHECK(plan_to_go_back(app, running));
        CHECK(read_file(place / "who") == "the version before");
    }
    SECTION("stopped after the first move")
    {
        plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) { rename_when_free(from, to, ec); throw Killed(); };
        CHECK_THROWS_AS(use_update(plan, error), Killed);
        is_back(running);
    }
    SECTION("stopped after the second move")
    {
        plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) { rename_when_free(from, to, ec); if (++moves == 2) throw Killed(); };
        CHECK_THROWS_AS(use_update(plan, error), Killed);
        CHECK(session_started(app, running) == 0); // it would offer the next version under the number of the one before
        count = std::to_string(before) + " 3 1 " + std::to_string(running) + "\n";
        is_back(running);
        CHECK(session_started(app, running) == before);
    }
    SECTION("the second move does not work, and neither does the way back")
    {
        plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
            if (++moves > 1) ec = std::make_error_code(std::errc::permission_denied);
            else rename_when_free(from, to, ec);
        };
        CHECK_FALSE(use_update(plan, error));
        is_back(running);
    }
    SECTION("the helper did not install it")
    {
        REQUIRE(use_update(plan, error));
        is_back(running);
    }
    SECTION("the count cannot be put back yet")
    {
        REQUIRE(use_update(plan, error));
        fs::create_directory(state / "previous.new");
        CHECK_FALSE(settle_update(app, running, when_free)); // so it is the count, and not a move before it
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        fs::remove(state / "previous.new");
        is_back(running);
    }
    SECTION("one of the three moves back is refused")
    {
        const int refused = GENERATE(1, 2, 3);
        CAPTURE(refused);
        REQUIRE(use_update(plan, error));
        int asked = 0;
        CHECK_FALSE(settle_update(app, running, [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
            if (++asked == refused) ec = std::make_error_code(std::errc::permission_denied);
            else rename_when_free(from, to, ec);
        }));
        CHECK(asked == refused); // one try, and nothing after it
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        is_back(running); // it is not offered before that, and one more call is enough
    }
    SECTION("the way back of the kept version was stopped before its last move")
    {
        REQUIRE(use_update(plan, error));
        fs::remove_all(state / "next");
        rename_when_free(state / "new", state / "next");
        write_file(state / "previous.txt", count);
        is_back(running);
    }
    SECTION("the helper did not install it, and the user put another build in place")
    {
        REQUIRE(use_update(plan, error));
        is_back(newer + 1);
    }
    SECTION("the update is dropped before the next session finds out")
    {
        REQUIRE(use_update(plan, error));
        drop_update(app, state);
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        is_back(running);
    }
    SECTION("the removal stops at its first step")
    {
        // Then the version from before has to stay whole, because old.txt still says that it is there.
        REQUIRE(use_update(plan, error));
        fs::remove(state / "old.txt");
        write_file(state / "old.txt" / "file", "like a file that cannot be removed");
        CHECK_FALSE(clear_next(state));
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        std::string reason;
        CHECK_FALSE(prepare_state_folder(state, reason));
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        write_file(next / "who", "another version");
        CHECK_FALSE(use_update(plan, reason));
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        CHECK(read_file(place / "who") == "the next version");
    }
    SECTION("it was installed")
    {
        REQUIRE(use_update(plan, error));
        write_file(place / "who", "the version that ran"); // the helper has exchanged the two
        CHECK(settle_update(app, newer));
        const std::optional<SwapPlan> back = plan_to_go_back(app, newer);
        REQUIRE(back);
        CHECK(back->build == running);
        CHECK(read_file(back->fresh / "who") == "the version that ran");
    }
}

TEST_CASE("The next update first gives the version from before its place back", "[update][prepare]")
{
    TempFolder     temp;
    const int      running = build_number(), before = running + 1, newer = running + 2;
    const fs::path app = temp.path / "App", state = state_folder(app);
    std::string    error;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "who", "the version before");
    write_file(state / "next" / "new" / "App" / "who", "the next version");
    REQUIRE(remember_previous(app, before));
    SwapPlan plan;
    plan.build     = newer;
    plan.installed = app;
    plan.state     = state;
    plan.fresh     = state / "next" / "new" / "App";
    plan.rename    = when_free;
    REQUIRE(use_update(plan, error)); // and the helper did not install it
    const std::string nobody = "http://127.0.0.1:1/";
    const auto        prepare = [&] { return prepare_update({ nobody + "m.json", nobody, true }, { newer, "1", "t", "", "", "", nobody + "p.zip", 1, "" }, app, {}, error); };
    SECTION("nothing runs from the folder")
    {
        CHECK_FALSE(prepare()); // nobody answers
        const std::optional<SwapPlan> back = plan_to_go_back(app, running);
        REQUIRE(back);
        CHECK(back->build == before);
        CHECK(read_file(back->fresh / "who") == "the version before");
    }
    SECTION("a program from the folder still runs")
    {
        // The rule for each test that starts a program: it has run its first line and has ended before its file goes. Every
        // wait has a limit.
        const fs::path program = state / fs::path(ONSLICER_TEST_APP).filename(), up = temp.path / "up";
        fs::copy_file(path_from_utf8(ONSLICER_TEST_APP), program);
        write_file(state / "what.txt", "write|" + path_to_utf8(up) + "|up\nsleep|20\n");
        struct Sleeper
        {
            ChildProcess process;
            ~Sleeper() { process.kill(); process.wait(5.); }
        } sleeper;
        const bool started = sleeper.process.start({ path_to_utf8(program), "argument" }, error);
        if (!started) temp.stays = true;
        REQUIRE(started);
        for (int i = 0; i < 300 && read_file(up).empty(); ++i) sleep_seconds(0.1);
        if (read_file(up).empty()) temp.stays = true;
        REQUIRE_FALSE(read_file(up).empty());
        write_file(state / "next" / "tried.txt", "ended 1000000000\n"); // long ago
        CHECK_FALSE(prepare());
        CHECK(read_file(state / "next" / "tried.txt").rfind("begun ", 0) == 0); // its end is not known yet
        CHECK(error == "a program still runs from the folder for updates. If it does not end by itself, restart the computer.");
        // Nor when the app reads that the last update failed.
        REQUIRE(claim_state_folder(app));
        write_file(state / "next" / "tried.txt", "ended 1000000000\n");
        write_file(state / "result.txt", "failed: a reason\n");
        CHECK(report_started(app, running) == "a reason");
        CHECK(read_file(state / "next" / "tried.txt").rfind("begun ", 0) == 0);
        CHECK(read_file(state / "old" / "App" / "who") == "the version before");
        CHECK(read_file(state / "new" / "App" / "who") == "the next version");
        // The same for the way back.
        REQUIRE(settle_update(app, running, when_free));
        REQUIRE(plan_to_go_back(app, running));
        error.clear();
        CHECK_FALSE(prepare_way_back(app, running, error));
        CHECK(error == "a program still runs from the folder for updates. If it does not end by itself, restart the computer.");
        CHECK_FALSE(fs::exists(state / fs::path(HELPER_PLACE).filename()));
        sleeper.process.kill();
        const bool ended = sleeper.process.wait(5.).has_value();
        if (!ended) temp.stays = true;
        CHECK(ended);
    }
}

TEST_CASE("The kept version is refused only when its file names another build", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), helper = state / "new" / "App" / HELPER_PLACE;
    std::string    error, reason = "from before";
    REQUIRE(prepare_state_folder(state, error));
    write_file(helper, "to have the folder");
    REQUIRE(remember_previous(app, 10));
    const std::optional<SwapPlan> plan = plan_to_go_back(app, 11);
    REQUIRE(plan);
    const auto line = [](const std::string &build) { return "onslicer-updater 1.2.3 build " + build + "\n"; };
    const auto file = [&](const std::string &text) { write_file(helper, std::string("\0\1 onslicer-updater\0", 20) + text + std::string("\0 the rest", 10)); };
    SECTION("the build of the plan") { file(line("10")); CHECK_FALSE(is_another_build(*plan, reason)); CHECK(reason.empty()); }
    SECTION("the same in both halves of a program for two processors") { file(line("10") + "code" + line("10")); CHECK_FALSE(is_another_build(*plan, reason)); CHECK(reason.empty()); }
    SECTION("another build")
    {
        const std::string other = GENERATE("9", "100", "1", "12");
        file(line(other));
        CHECK(is_another_build(*plan, reason));
        CHECK(reason == "it is build " + other);
    }
    SECTION("not known")
    {
        SECTION("two different builds") { file(line("10") + line("12")); }
        SECTION("no text") { file(""); }
        SECTION("the text of an older helper") { file("onslicer-updater 1.2.3\n"); }
        SECTION("no number") { file(line("")); }
        SECTION("more than a number") { file(line("12x")); }
        SECTION("a number that is too long") { file(line("12345678901234567890")); }
        SECTION("cut short in the number") { write_file(helper, "onslicer-updater 1.2.3 build 1"); }
        SECTION("an empty file") { write_file(helper, ""); }
        SECTION("no file") { fs::remove(helper); }
        SECTION("a folder") { fs::remove(helper); fs::create_directory(helper); }
        SECTION("too large for a helper") { file(line("12")); fs::resize_file(helper, (64 << 20) + 1); }
        CHECK_FALSE(is_another_build(*plan, reason));
        CHECK(reason == "it cannot be read from its file");
        // The same for an unpacked package.
        CHECK_FALSE(has_build(plan->fresh, 12, error));
        CHECK(error == "the build of the new version cannot be read from its file");
    }
}

TEST_CASE("The build is found in the file of the real helper", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), helper = state / "new" / "App" / HELPER_PLACE;
    std::string    error, reason;
    REQUIRE(prepare_state_folder(state, error));
    write_file(helper, read_file(path_from_utf8(ONSLICER_HELPER))); // read only, not started
    SwapPlan plan;
    plan.state = state;
    plan.fresh = state / "new" / "App";
    plan.build = ONSLICER_TEST_HELPER_BUILD;
    CHECK_FALSE(is_another_build(plan, reason));
    CHECK(reason.empty());
    ++plan.build;
    CHECK(is_another_build(plan, reason));
    CHECK(reason == "it is build " + std::to_string(ONSLICER_TEST_HELPER_BUILD));
    // The same for an unpacked package.
    CHECK(has_build(plan.fresh, ONSLICER_TEST_HELPER_BUILD, error));
    CHECK_FALSE(has_build(plan.fresh, ONSLICER_TEST_HELPER_BUILD + 1, error));
    CHECK(error == "the package does not contain build " + std::to_string(ONSLICER_TEST_HELPER_BUILD + 1));
}

TEST_CASE("A removal of the whole folder begins with the texts that name the versions", "[update][prepare]")
{
    TempFolder        temp;
    const fs::path    app = temp.path / "App", state = state_folder(app);
    const std::string text = GENERATE(as<std::string>{}, "old.txt", "previous.txt");
    CAPTURE(text);
    std::string error;
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "who", "one version");
    write_file(state / "old" / "App" / "who", "another version");
    write_file(state / text / "file", "like a file that cannot be removed");
    CHECK_FALSE(prepare_state_folder(state, error));
    remove_state_folder(state);
    CHECK(read_file(state / "new" / "App" / "who") == "one version");
    CHECK(read_file(state / "old" / "App" / "who") == "another version");
}

TEST_CASE("The copy of the helper is a new file", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path from = temp.path / "from", to = temp.path / "to", linked = temp.path / "linked";
    std::string    error;
    write_file(from, "the new helper");
    write_file(to, "the old helper");
    fs::create_hard_link(to, linked);
    REQUIRE(copy_helper(from, to, error));
    CHECK(read_file(to) == "the new helper");
    CHECK(read_file(linked) == "the old helper");
}

TEST_CASE("An update that was started for a trial stays until the clean-up", "[update][prepare]")
{
    TempFolder     temp;
    const int      running = build_number(), before = running + 1;
    const fs::path app = temp.path / "App", state = state_folder(app), who = state / "next" / "new" / "App" / "who";
    std::string    error;
    fs::create_directories(app);
    REQUIRE(prepare_state_folder(state, error));
    REQUIRE(claim_state_folder(app));
    write_file(who, "the next version");
    write_file(state / "next" / "tried.txt", "a program in this folder was started\n");
    SECTION("without a version from before")
    {
        drop_update(app, state);
        CHECK(fs::exists(who));
        CHECK_FALSE(plan_to_go_back(app, running));
        // Another copy in the same folder is not held up by it.
        fs::create_directories(temp.path / "Other");
        CHECK(other_owner(temp.path / "Other").empty());
        // The clean-up: nothing is kept, so all goes.
        CHECK(session_started(app, running) == 0);
        CHECK(session_lasted(app, running));
        remove_state_folder(state);
        CHECK_FALSE(fs::exists(state));
    }
    SECTION("beside a version from before")
    {
        write_file(state / "new" / "App" / "who", "the version before");
        REQUIRE(remember_previous(app, before));
        drop_update(app, state);
        CHECK(fs::exists(who));
        CHECK(fs::exists(state / "app.txt"));
        REQUIRE(plan_to_go_back(app, running));
        CHECK(plan_to_go_back(app, running)->build == before);
        CHECK(clear_next(state));
        CHECK_FALSE(fs::exists(state / "next"));
        CHECK(read_file(state / "new" / "App" / "who") == "the version before");
    }
    SECTION("the next update removes it first")
    {
        drop_update(app, state);
        REQUIRE(prepare_state_folder(state, error));
        CHECK_FALSE(fs::exists(state / "next"));
    }
}

TEST_CASE("A version that the helper took back stays for a minute, too", "[update][prepare]")
{
    TempFolder        temp;
    const fs::path    app = temp.path / "App", state = state_folder(app), who = state / "new" / "App" / "who", tried = state / "next" / "tried.txt";
    const std::string nobody = "http://127.0.0.1:1/", old = "ended 1000000000\n"; // the end of its trial
    std::string       error;
    int               asked = 0;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    REQUIRE(claim_state_folder(app));
    write_file(who, "the new version");
    write_file(tried, old);
    // After an exchange that went well nothing changes.
    write_file(state / "result.txt", "updated\n");
    CHECK(report_started(app, build_number()).empty());
    CHECK(read_file(tried) == old);
    // The new version has ended before the helper writes this. The second one was cut off.
    const bool whole = GENERATE(true, false);
    write_file(state / "result.txt", whole ? "failed: a reason\n" : "fail");
    CHECK(report_started(app, build_number()) == (whole ? "a reason" : ""));
    CHECK(read_file(tried).rfind("ended ", 0) == 0);
    CHECK(read_file(tried) != old);
    // The user tries again at once, and stops while it waits.
    CHECK_FALSE(prepare_update({ nobody + "m.json", nobody, true }, { build_number() + 1, "1", "t", "", "", "", nobody + "p.zip", 1, "" }, app, [&](uint64_t, uint64_t) { return ++asked < 3; }, error));
    CHECK(asked == 3);
    CHECK(read_file(who) == "the new version");
    CHECK(was_just_tried(state));
}

// The user goes back to the version from before, and that one is updated at once.
TEST_CASE("After a way back the newer version stays for a minute, too", "[update][prepare]")
{
    TempFolder        temp;
    const int         running = build_number(), newer = running + 1, before = running + 2;
    const fs::path    app = temp.path / "App", state = state_folder(app), place = state / "new" / "App", next = state / "next" / "new" / "App", tried = state / "next" / "tried.txt";
    const std::string nobody = "http://127.0.0.1:1/";
    const bool        kept_one = GENERATE(false, true); // did the version that is put back keep one itself?
    std::string       error;
    int               asked = 0;
    CAPTURE(kept_one);
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    REQUIRE(claim_state_folder(app));
    // The update to the newer version. The files of the app itself stay: only the folder for updates matters here.
    if (kept_one) {
        write_file(place / "who", "the version before");
        REQUIRE(remember_previous(app, before));
    }
    write_file(next / "who", "the newer version");
    SwapPlan plan;
    plan.build     = newer;
    plan.installed = app;
    plan.state     = state;
    plan.fresh     = next;
    plan.rename    = when_free;
    REQUIRE(use_update(plan, error));
    write_file(place / "who", "the version that runs now"); // the helper has exchanged the two
    // The clean-up of the newer version has not come yet, or only half of it.
    if (!kept_one) fs::remove_all(state / "next");

    // The way back, as the app does it when it quits.
    std::optional<SwapPlan> back = plan_to_go_back(app, newer);
    REQUIRE(back);
    REQUIRE(back->build == running);
    REQUIRE(use_update(*back, error));
    write_file(place / "who", "the newer version"); // exchanged again
    CHECK(report_started(app, running).empty());
    write_file(state / "result.txt", "updated\n");

    const auto prepare = [&] {
        return prepare_update({ nobody + "m.json", nobody, true }, { newer + 2, "1", "t", "", "", "", nobody + "p.zip", 1, "" }, app, [&](uint64_t, uint64_t) { return ++asked < 3; }, error);
    };
    // It has just ended. The user stops the update while it waits.
    CHECK_FALSE(prepare());
    CHECK(asked == 3);
    CHECK(read_file(place / "who") == "the newer version");
    CHECK(was_just_tried(state));
    // Reading the result does not end the minute.
    CHECK(report_started(app, running).empty());
    CHECK(was_just_tried(state));
    // After it the next update removes that version, and keeps the one from before.
    write_file(tried, "ended 1000000000\n");
    CHECK_FALSE(prepare()); // nobody answers
    CHECK(read_file(place / "who") == (kept_one ? "the version before" : ""));
    CHECK_FALSE(fs::exists(state / "next"));
    const std::optional<SwapPlan> still = plan_to_go_back(app, running);
    CHECK(still.has_value() == kept_one);
    if (still) CHECK(still->build == before);
}

TEST_CASE("The minute after a trial begins at its end", "[update][prepare]")
{
    TempFolder     temp;
    const fs::path state = temp.path / "state", tried = state / "next" / "tried.txt";
    std::string    error, during;
    fs::create_directories(state / "next");
    const auto stamp = [&] { return std::stoll(read_file(tried).substr(6)); };
    long long  begun = 0;
    const auto app   = [&] {
        during = read_file(tried);
        begun  = stamp();
        CHECK(comes_true([&] { return clock_in_seconds() >= begun + 2; }));
        return true;
    };
    const auto yes = [] { return true; };
    SECTION("the user stops it during the first one")
    {
        bool helper = false;
        int  asked  = 0;
        CHECK_FALSE(try_version(state, [&] { return ++asked < 2; }, app, [&] { return helper = true; }, error));
        CHECK_FALSE(helper);
        CHECK(error.empty());
        CHECK(stamp() >= begun + 2);
    }
    SECTION("the user stopped it before, while it was unpacked")
    {
        CHECK_FALSE(try_version(state, [] { return false; }, app, app, error));
        CHECK(during.empty());
        CHECK(error.empty());
        CHECK_FALSE(fs::exists(tried)); // so its files need not stay
    }
    SECTION("both start, or one does not")
    {
        const bool starts = GENERATE(true, false);
        CHECK(try_version(state, yes, app, [&] { return starts; }, error) == starts);
        CHECK(during.rfind("begun ", 0) == 0);
        CHECK(read_file(tried).rfind("ended ", 0) == 0);
        CHECK(stamp() >= begun + 2);
        CHECK(was_just_tried(state));
    }
    SECTION("it ends with an exception")
    {
        CHECK_THROWS(try_version(state, yes, app, []() -> bool { throw std::runtime_error("no memory"); }, error));
        CHECK(read_file(tried) == during);
        CHECK(was_just_tried(state));
        CHECK(stamp() >= begun + 2);
    }
    SECTION("the mark cannot be written")
    {
        write_file(tried / "file", "");
        CHECK_FALSE(try_version(state, yes, app, app, error));
        CHECK(during.empty()); // nothing was started
        CHECK(error == "the disk cannot be written");
        CHECK(was_just_tried(state));
    }
}

TEST_CASE("The next update waits a minute after the end of one that was tried", "[update][prepare]")
{
    TempFolder        temp;
    const fs::path    app = temp.path / "App", state = state_folder(app), who = state / "next" / "new" / "App" / "who", tried = state / "next" / "tried.txt";
    const std::string nobody = "http://127.0.0.1:1/";
    std::string       error;
    int               asked = 0;
    fs::create_directories(file_list_in(app).parent_path());
    write_file(app / HELPER_PLACE, "program");
    REQUIRE(write_file_list(app, error));
    REQUIRE(prepare_state_folder(state, error));
    REQUIRE(claim_state_folder(app));
    CHECK_FALSE(was_just_tried(state)); // nothing is there
    write_file(who, "the next version");
    CHECK_FALSE(was_just_tried(state)); // no program was started
    const auto time = [](int seconds) { return std::to_string(clock_in_seconds() + seconds) + "\n"; };
    // Nobody has seen the end, or the clock was set back: the minute begins now. The time of the file does not count.
    const std::string mark = GENERATE(as<std::string>{}, "", "a program in this folder was started\n", "begun -600", "ended 86400", "ended -5\n", "ended -9223372036854775808\n", "ended 17");
    CAPTURE(mark);
    write_file(tried, mark == "begun -600" || mark == "ended 86400" ? mark.substr(0, 6) + time(std::stoi(mark.substr(6))) : mark);
    fs::last_write_time(tried, fs::file_time_type::clock::now() - std::chrono::hours(1));
    const long long before = clock_in_seconds();
    CHECK(was_just_tried(state));
    const long long after = clock_in_seconds();
    REQUIRE(read_file(tried).rfind("ended ", 0) == 0);
    const long long ended = std::stoll(read_file(tried).substr(6));
    CHECK(ended >= before);
    CHECK(ended <= after);
    const auto prepare = [&] {
        return prepare_update({ nobody + "m.json", nobody, true }, { build_number() + 1, "1", "t", "", "", "", nobody + "p.zip", 1, "" }, app, [&](uint64_t, uint64_t) { return ++asked < 3; }, error);
    };
    // The user can stop it while it waits.
    CHECK_FALSE(prepare());
    CHECK(asked == 3);
    CHECK(read_file(who) == "the next version");
    // After 50 seconds it still waits, and the minute does not begin again. When the minute was over by the end of a round,
    // that round says nothing, and there is another one.
    bool counts = false;
    for (int round = 0; round < 10 && !counts; ++round) {
        const long long   begin  = clock_in_seconds() - 50;
        const std::string recent = "ended " + std::to_string(begin) + "\n";
        write_file(tried, recent);
        const bool        waits = was_just_tried(state);
        const std::string kept  = read_file(tried);
        counts                  = clock_in_seconds() - begin <= 60;
        if (!counts) continue;
        CHECK(waits);
        CHECK(kept == recent);
    }
    CHECK(counts); // else each of the ten rounds took more than 10 seconds
    // After that it is removed at once, whatever clock the disk has.
    write_file(tried, "ended " + time(-120));
    fs::last_write_time(tried, fs::file_time_type::clock::now() + std::chrono::hours(1));
    CHECK_FALSE(was_just_tried(state));
    CHECK_FALSE(prepare()); // nobody answers
    CHECK_FALSE(fs::exists(who));
}
