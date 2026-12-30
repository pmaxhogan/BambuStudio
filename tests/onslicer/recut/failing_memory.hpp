#ifndef slic3r_onslicer_tests_failing_memory_hpp_
#define slic3r_onslicer_tests_failing_memory_hpp_

#include <cstddef>

// Counts the requests for memory of this thread, and can refuse one. test_memory.cpp replaces `operator new` of the test
// program for it. What asks malloc() directly is not counted.
// Not for code that reads or writes JSON: refuse none while values of that library are alive.
namespace RecutTest {

struct Memory
{
    // Until stop(). The request with this number fails, counted from 1, and with `lasting` all after it. 0: none.
    static void   start(size_t fails_at = 0, bool lasting = false);
    static size_t stop(); // how many there were
    static size_t so_far();
    static size_t largest(); // bytes of the largest one since start()
    static void   refuse_no_more();
    static bool   was_refused(); // since start()
};

} // namespace RecutTest

#endif // slic3r_onslicer_tests_failing_memory_hpp_
