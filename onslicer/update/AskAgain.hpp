#ifndef onslicer_update_AskAgain_hpp_
#define onslicer_update_AskAgain_hpp_

namespace Slic3r { namespace Onslicer {

// Before the app goes back to the version from before, it has to be the only process of the app. True when it is. Else
// `ask` asks the user, who says whether to look again: once for each Yes, never by itself. False after a No.
// `busy` is false when this begins, and true until it returns, so also between a question and the next look.
template<class Alone, class Ask> bool alone_or_asked(bool &busy, Alone &&alone, Ask &&ask)
{
    struct Busy
    {
        bool &flag;
        explicit Busy(bool &flag) : flag(flag) { flag = true; }
        ~Busy() { flag = false; }
    };
    const Busy until_the_last_look(busy);
    while (!alone())
        if (!ask()) return false;
    return true;
}

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_AskAgain_hpp_
