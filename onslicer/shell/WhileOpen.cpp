#include "WhileOpen.hpp"

namespace Onslicer {

std::function<void()> WhileOpen::wrap(std::function<void()> action, std::function<void()> dropped) const
{
    return [open = std::weak_ptr<bool>(m_open), action = std::move(action), dropped = std::move(dropped)] {
        const std::shared_ptr<bool> is_open = open.lock();
        if (!is_open)
            return;
        if (const std::function<void()> &next = *is_open ? action : dropped)
            next();
    };
}

} // namespace Onslicer
