#ifndef slic3r_onslicer_Random_hpp_
#define slic3r_onslicer_Random_hpp_

// Random numbers that are the same with every compiler and standard library, so that a project gives the same answer
// on a Mac and on Windows. The standard fixes the output of std::mt19937, but not that of std::uniform_real_distribution,
// std::shuffle and std::sample. Do not use those in the code of the fork.
//
// Draw one number for each statement. The order in which the arguments of a call are worked out is not fixed either.

#include <cstdint>
#include <random>
#include <utility>
#include <vector>

namespace Slic3r { namespace Recut {

class Random
{
public:
    explicit Random(uint32_t seed) : m_engine(seed) {}
    // 0 <= x < 1, with 53 random bits
    double unit()
    {
        const uint64_t high = m_engine() >> 5;
        const uint64_t low  = m_engine() >> 6;
        return double(high << 26 | low) / 9007199254740992.;
    }
    // 0 <= x < n, each equally likely
    uint32_t below(uint32_t n)
    {
        const uint32_t reject = uint32_t(-n) % n; // so many values at the start would come up once too often
        uint32_t       x      = uint32_t(m_engine());
        while (x < reject)
            x = uint32_t(m_engine());
        return x % n;
    }
    template<class T> void shuffle(std::vector<T> &v)
    {
        for (size_t i = v.size(); i > 1; --i) {
            const size_t j = below(uint32_t(i));
            std::swap(v[i - 1], v[j]);
        }
    }

private:
    std::mt19937 m_engine;
};

}} // namespace Slic3r::Recut

#endif
