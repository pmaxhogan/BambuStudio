#include <catch2/catch.hpp>

#include "onslicer/shell/UserAgent.hpp"

#include <string>

using Slic3r::Onslicer::own_user_agent;

namespace {
const std::string own = "Onslicer/1.2 (fork of Bambu Studio 1.2)";
}

TEST_CASE("A web view gets the fork's name in the place of the official app's words", "[user_agent]")
{
    CHECK(own_user_agent("Mozilla/5.0 (Macintosh) AppleWebKit/605 (KHTML, like Gecko) BBL-Slicer/v1.2 (dark) BBL-Language/en", own) ==
          "Mozilla/5.0 (Macintosh) AppleWebKit/605 (KHTML, like Gecko) " + own + " (dark)");
    CHECK(own_user_agent("Mozilla/5.0 Edg/107.0.1 BBL-Slicer/v1.2 (light) BBL-Language/de", own) == "Mozilla/5.0 Edg/107.0.1 " + own + " (light)");
}

TEST_CASE("A user agent with other words gets the fork's name too, and only once", "[user_agent]")
{
    CHECK(own_user_agent("Mozilla/5.0 (light)", own) == "Mozilla/5.0 (light) " + own);
    CHECK(own_user_agent("BBL-Studio/v2 Mozilla/5.0 (BBL-Slicer/v3;", own) == own + " Mozilla/5.0");
    CHECK(own_user_agent("", own) == own);
    const std::string once = own_user_agent("Mozilla/5.0 BBL-Slicer/v1.2 (dark)", own);
    CHECK(own_user_agent(once, own) == once);
}
