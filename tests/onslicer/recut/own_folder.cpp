// Each run of a test case has a new folder for the files that a project keeps, also each run for another of its sections.
// So it gives the same alone and after others.
#define CATCH_CONFIG_EXTERNAL_INTERFACES
#include "recut_utils.hpp"

#include "libslic3r/Utils.hpp"

namespace {

struct OwnFolder : Catch::TestEventListenerBase
{
    using TestEventListenerBase::TestEventListenerBase;
    void sectionStarting(const Catch::SectionInfo &info) override
    {
        // The outermost section is the test case itself, once for each run.
        if (m_sectionStack.empty()) {
            const boost::filesystem::path folder = RecutTest::test_folder();
            boost::filesystem::create_directories(folder);
            Slic3r::set_temporary_dir(folder.string());
        }
        TestEventListenerBase::sectionStarting(info);
    }
};
CATCH_REGISTER_LISTENER(OwnFolder)

} // namespace
