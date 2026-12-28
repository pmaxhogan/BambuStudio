// Stands in for the app in the tests, on every system. what.txt next to it says what it does, one step per line:
//   add|<file>|<text>     appends the text and the first argument
//   write|<file>|<text>
//   sleep|<seconds>
//   wait|<file>           until the test has written this file. After 60 seconds it gives up and ends with code 9.
//   exit|<code>
// Before that, also with --sleep: a first line ran|<folder> makes it write its mark (stand_ins.hpp).
// Three uses without what.txt: --sleep <seconds> [<file>], which ends earlier when the file is there; --runs <file>, which
// writes the file and then runs for a minute; and --orphan <seconds> <file> [<file for --sleep>], which leaves a process
// behind that is not a child of the test and writes its id to the file.
#include "onslicer/process/Process.hpp"
#include "onslicer/update/Swap.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

using namespace Slic3r::Onslicer;

// False when the file did not come in this time, and when its folder is gone: then the test is over, and nobody writes it.
static bool wait_for(const std::string &file, double seconds)
{
    const auto                  end  = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    const std::filesystem::path path = path_from_utf8(file);
    std::error_code             ec;
    while (!std::filesystem::exists(path, ec)) {
        if (std::chrono::steady_clock::now() >= end) return false;
        if (!std::filesystem::exists(path.parent_path(), ec) && !ec) return false; // with an error nobody knows
        sleep_seconds(0.02);
    }
    return true;
}

int main()
{
    const std::vector<std::string> argv = this_arguments();
    std::ifstream                  what(path_from_utf8(this_program()).parent_path() / "what.txt");
    if (std::string line; std::getline(what, line) && line.rfind("ran|", 0) == 0)
        std::ofstream(path_from_utf8(line.substr(4)) / std::to_string(this_process())) << "runs\n";
    else {
        what.clear();
        what.seekg(0);
    }
    if (argv.size() == 2 && argv[0] == "--sleep") {
        sleep_seconds(std::atof(argv[1].c_str()));
        return 0;
    }
    if (argv.size() == 3 && argv[0] == "--sleep") return wait_for(argv[2], std::atof(argv[1].c_str())) ? 0 : 9;
    if (argv.size() == 2 && argv[0] == "--runs") {
        std::ofstream(path_from_utf8(argv[1])) << "runs\n";
        sleep_seconds(60.);
        return 0;
    }
    if ((argv.size() == 3 || argv.size() == 4) && argv[0] == "--orphan") {
        ChildProcess             orphan;
        std::string              error;
        std::vector<std::string> command{ this_program(), "--sleep", argv[1] };
        if (argv.size() == 4) command.push_back(argv[3]);
        if (!orphan.start(command, error)) return 1;
        std::ofstream(path_from_utf8(argv[2])) << orphan.pid();
        return 0;
    }
    for (std::string line; std::getline(what, line);) {
        std::istringstream in(line);
        std::string        step, first, text;
        std::getline(in, step, '|');
        std::getline(in, first, '|');
        std::getline(in, text);
        if (step == "add") std::ofstream(path_from_utf8(first), std::ios::app | std::ios::binary) << text << ' ' << (argv.empty() ? "" : argv[0]) << '\n';
        if (step == "write") std::ofstream(path_from_utf8(first), std::ios::binary) << text << '\n';
        if (step == "sleep") sleep_seconds(std::atof(first.c_str()));
        if (step == "wait" && !wait_for(first, 60.)) return 9;
        if (step == "exit") return std::atoi(first.c_str());
    }
    return 0;
}
