#ifndef __APPLE__

#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>

#else

// On macOS the program starts nothing before somebody has asked for it, see README.md.
#define CATCH_CONFIG_RUNNER
#include <catch2/catch.hpp>

#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char *argv[])
{
    const int  left_out = 77; // ctest shows it as skipped, see CMakeLists.txt
    const auto is       = [](const char *variable, const std::string &value) {
        const char *given = std::getenv(variable);
        return given && given == value;
    };
    if (!is("GITHUB_ACTIONS", "true") && !is("ONSLICER_TEST_OWN_PROGRAMS", "1")) {
        std::cout << "Left out: these cases start programs that they make themselves. Set ONSLICER_TEST_OWN_PROGRAMS=1 to run them." << std::endl;
        return left_out;
    }
    // Otherwise the number of failed checks, and that many are not "skipped".
    const int failed = Catch::Session().run(argc, argv);
    return failed == left_out ? 1 : failed;
}

#endif
