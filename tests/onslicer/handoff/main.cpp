#define CATCH_CONFIG_RUNNER
#include <catch2/catch.hpp>

#include "libslic3r/Log.hpp"

int main(int argc, char *argv[])
{
    // libslic3r, which has the settings folder, logs only errors unless it is told otherwise. Some tests read the warnings.
    Slic3r::set_logging_level(5);
    return Catch::Session().run(argc, argv);
}
