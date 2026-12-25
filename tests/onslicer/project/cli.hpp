// Runs the program itself.
#ifndef ONSLICER_TEST_CLI_HPP
#define ONSLICER_TEST_CLI_HPP

#include "fixtures.hpp"

#include "onslicer/Policy.hpp"

#include <boost/process.hpp>

namespace Fixtures {

struct Run
{
    int  code;
    Json json;
};

inline Run run(std::vector<std::string> args, const Folder &folder)
{
    args.insert(args.end(), { "--temp-dir", folder.folder("tmp") });
    boost::process::ipstream out;
    boost::process::child    child(ONSLICER_CLI, boost::process::args(args), boost::process::std_out > out, boost::process::std_err > boost::process::null);
    const std::string        text{ std::istreambuf_iterator<char>(out), std::istreambuf_iterator<char>() };
    child.wait();
    return { child.exit_code(), Json::parse(text) };
}

} // namespace Fixtures

#endif
