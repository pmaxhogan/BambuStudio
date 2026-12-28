#ifndef onslicer_shell_WhileOpen_hpp_
#define onslicer_shell_WhileOpen_hpp_

#include <functional>
#include <memory>
#include <string>

namespace Onslicer {

// Work that waits in the queue of the main thread for a window. It runs only while the window is open: not after close(),
// and not after this object is gone. wrap() may be called on any thread, everything else belongs to the main thread.
class WhileOpen
{
public:
    // `dropped` runs in the place of `action` after close(). Nothing runs when this object is gone. The result never throws:
    // `failed` gets the reason when `action` did, to tell the user.
    std::function<void()> wrap(std::function<void()> action, std::function<void()> dropped = {}, std::function<void(const std::string &)> failed = {}) const;
    // The same for an action that ends in a function of the app that opens windows. `check` is the part before it, with the
    // promises of wrap(), and says whether to go on. `action` runs after it, and nothing here catches what it throws.
    std::function<void()> wrap_before(std::function<bool()> check, std::function<void()> action, std::function<void()> dropped = {}, std::function<void(const std::string &)> failed = {}) const;
    void                  close() { *m_open = false; }

private:
    std::shared_ptr<bool> m_open = std::make_shared<bool>(true);
};

} // namespace Onslicer

#endif
