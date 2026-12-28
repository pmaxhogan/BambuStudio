// What an update leaves behind when it does not get ready, and what the app and the helper tell each other by files. No
// case here starts the helper.
#include <catch2/catch.hpp>

#include "test_utils.hpp"
#include "../handoff/log_text.hpp"
#include "onslicer/update/FileList.hpp"

#include <boost/asio.hpp>

#include <stdexcept>

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

namespace {

struct NoStdException {};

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
