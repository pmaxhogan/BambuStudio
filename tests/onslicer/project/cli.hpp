// Runs the program itself.
#ifndef ONSLICER_TEST_CLI_HPP
#define ONSLICER_TEST_CLI_HPP

#include "fixtures.hpp"

#include <catch2/catch.hpp>

#include "onslicer/Policy.hpp"

#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/process.hpp>

namespace Fixtures {

// Another folder for temporary files, also for programs that are started.
class OtherTemp
{
public:
    explicit OtherTemp(const std::string &folder)
    {
        if (const char *const before = boost::nowide::getenv(Name))
            m_before = before;
        boost::nowide::setenv(Name, folder.c_str(), 1);
    }
    ~OtherTemp()
    {
        if (m_before)
            boost::nowide::setenv(Name, m_before->c_str(), 1);
        else
            boost::nowide::unsetenv(Name);
    }
    OtherTemp(const OtherTemp &) = delete;
    OtherTemp &operator=(const OtherTemp &) = delete;

private:
#ifdef _WIN32
    static constexpr const char *Name = "TMP";
#else
    static constexpr const char *Name = "TMPDIR";
#endif
    std::optional<std::string> m_before;
};

// Null when the result has none with this code.
inline const Json *finding(const Json &result, const std::string &code)
{
    for (const Json &f : result["findings"])
        if (f["code"] == code)
            return &f;
    return nullptr;
}

struct Run
{
    int  code;
    Json json;
};

inline Run run_exactly(const std::vector<std::string> &args)
{
    boost::process::ipstream out;
#ifdef _WIN32
    // Otherwise the arguments go through the code page of the PC, which does not have all characters.
    std::vector<std::wstring> given;
    for (const std::string &arg : args)
        given.push_back(boost::nowide::widen(arg));
    const std::wstring program = boost::nowide::widen(ONSLICER_CLI);
#else
    const std::vector<std::string> &given   = args;
    const std::string               program = ONSLICER_CLI;
#endif
    boost::process::child    child(program, boost::process::args(given), boost::process::std_out > out, boost::process::std_err > boost::process::null);
    const std::string        text{ std::istreambuf_iterator<char>(out), std::istreambuf_iterator<char>() };
    child.wait();
    const Run result{ child.exit_code(), Json::parse(text) };
    CHECK(result.json.begin().key() == "contract");
    CHECK(result.json["contract"] == 5);
    return result;
}
inline Run run(std::vector<std::string> args, const Folder &folder)
{
    args.insert(args.end(), { "--temp-dir", folder.folder("tmp") });
    return run_exactly(args);
}

} // namespace Fixtures

#endif
