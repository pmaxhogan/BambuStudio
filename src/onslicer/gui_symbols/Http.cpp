// The members of Slic3r::Http that libslic3r uses, to fetch a key for its encrypted log. Programs that link
// onslicer_gui_symbols never do that and must not use the network. If one ever gets here, it says so and stops.
#include "slic3r/Utils/Http.hpp"

#include <cstdio>
#include <cstdlib>

namespace Slic3r {

struct Http::priv
{};

[[noreturn]] static void not_available(const char *name)
{
    std::fprintf(stderr, "Slic3r::Http::%s was called, but this program has no network code (src/onslicer/gui_symbols/Http.cpp)\n", name);
    std::fflush(stderr);
    std::abort();
}

Http Http::get(std::string) { not_available("get"); }
Http::~Http() { not_available("~Http"); }
Http &Http::timeout_max(long) { not_available("timeout_max"); }
Http &Http::on_complete(CompleteFn) { not_available("on_complete"); }
Http &Http::on_error(ErrorFn) { not_available("on_error"); }
void  Http::perform_sync() { not_available("perform_sync"); }

} // namespace Slic3r
