// On its own, so that a new build number recompiles only this file.
#include "Update.hpp"

#ifndef ONSLICER_BUILD_NUMBER
#define ONSLICER_BUILD_NUMBER 0
#endif

namespace Slic3r { namespace Onslicer {

int build_number() { return ONSLICER_BUILD_NUMBER; }

Feed release_feed()
{
#ifdef ONSLICER_TEST_FEED
    return { ONSLICER_TEST_FEED "/onslicer-update.json", ONSLICER_TEST_FEED "/", true };
#else
    return { "https://github.com/pmaxhogan/BambuStudio/releases/latest/download/onslicer-update.json", "https://github.com/pmaxhogan/BambuStudio/releases/download/", false };
#endif
}

}} // namespace Slic3r::Onslicer
