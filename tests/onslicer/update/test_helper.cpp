// The helper program with trouble on purpose. helper.cpp is compiled with run_swap() renamed to the function below, so its
// main() is the real one. The file "trouble" in the state folder says at which step, or "outside" of the exchange.
#include "onslicer/update/Swap.hpp"

#include <fstream>
#include <stdexcept>

namespace Slic3r { namespace Onslicer {

bool run_swap_with_trouble(const SwapPlan &given)
{
    SwapPlan    plan = given;
    std::string where;
    std::ifstream(plan.state / "trouble") >> where;
    if (where == "outside") throw std::runtime_error("trouble");
    int steps         = 0;
    plan.lock_timeout = 1.;
    plan.step         = [&] { if (++steps == std::stoi(where)) throw 1; };
    plan.tell         = [&](const std::string &text) { std::ofstream(plan.state / "told") << text; }; // no window in a test
    return run_swap(plan);
}

}} // namespace Slic3r::Onslicer
