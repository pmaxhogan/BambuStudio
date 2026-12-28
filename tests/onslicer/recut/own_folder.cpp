// Each test case has a new folder for the files that a project keeps, so it gives the same alone and after others.
#define CATCH_CONFIG_EXTERNAL_INTERFACES
#include "recut_utils.hpp"

#include "libslic3r/Utils.hpp"

namespace {

struct OwnFolder : Catch::TestEventListenerBase
{
    using TestEventListenerBase::TestEventListenerBase;
    void testCaseStarting(const Catch::TestCaseInfo &info) override
    {
        TestEventListenerBase::testCaseStarting(info);
        const boost::filesystem::path folder = RecutTest::test_folder();
        boost::filesystem::create_directories(folder);
        Slic3r::set_temporary_dir(folder.string());
    }
};
CATCH_REGISTER_LISTENER(OwnFolder)

} // namespace
