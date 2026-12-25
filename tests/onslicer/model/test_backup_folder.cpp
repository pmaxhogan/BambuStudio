#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"

namespace fs = boost::filesystem;

// The folder of the last project is removed by another thread, while the next project already asks for its own.
TEST_CASE("Each new project gets a folder of its own, also twice in one second", "[model]")
{
    const std::string before = Slic3r::temporary_dir();
    const fs::path    root   = fs::temp_directory_path() / fs::unique_path("onslicer-model-%%%%%%%%");
    fs::create_directories(root);
    Slic3r::set_temporary_dir(root.string());
    int same = 0, thrown = 0, missing = 0;
    {
        Slic3r::Model model;
        std::string   last;
        for (int i = 0; i < 300; ++i) {
            try {
                const std::string path = model.get_backup_path();
                same += path == last;
                last = path;
                missing += !fs::exists(path + "/3D/Objects");
                model.set_backup_path("");
            } catch (const std::exception &e) {
                UNSCOPED_INFO(e.what());
                ++thrown;
            }
        }
    }
    CHECK(same == 0);
    CHECK(thrown == 0);
    CHECK(missing == 0);
    Slic3r::set_temporary_dir(before);
    boost::system::error_code ec;
    fs::remove_all(root, ec);
}
