#include "WhileOpen.hpp"

#include "onslicer/process/Guard.hpp"

namespace Onslicer {

std::function<void()> WhileOpen::wrap(std::function<void()> action, std::function<void()> dropped, std::function<void(const std::string &)> failed) const
{
    return [open = std::weak_ptr<bool>(m_open), action = std::move(action), dropped = std::move(dropped), failed = std::move(failed)] {
        const std::shared_ptr<bool> is_open = open.lock();
        if (!is_open)
            return;
        if (const std::function<void()> &next = *is_open ? action : dropped)
            Slic3r::Onslicer::guarded("work for a window", next, [&](const std::string &why) {
                if (failed && *is_open && is_open.use_count() > 1) // the work may have closed the window, or ended it
                    failed(why);
            });
    };
}

std::function<void()> WhileOpen::wrap_before(std::function<bool()> check, std::function<void()> action, std::function<void()> dropped, std::function<void(const std::string &)> failed) const
{
    const auto go_on = std::make_shared<bool>(false);
    return [open = std::weak_ptr<bool>(m_open), go_on, action = std::move(action),
            guarded_part = wrap([go_on, check = std::move(check)] { *go_on = check(); }, std::move(dropped), std::move(failed))] {
        *go_on = false;
        guarded_part();
        const std::shared_ptr<bool> is_open = open.lock();
        if (*go_on && is_open && *is_open)
            action();
    };
}

} // namespace Onslicer
