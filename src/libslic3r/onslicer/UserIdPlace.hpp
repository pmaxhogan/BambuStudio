#ifndef slic3r_onslicer_UserIdPlace_hpp_
#define slic3r_onslicer_UserIdPlace_hpp_

#include <cstddef>
#include <string>

namespace Onslicer {

// Where the folder with the user id begins in a path under the user's own folder. The log masks the id by its place, and
// in_stock is that place when the settings folder has the name of the stock app. The fork's name is shorter. The fork
// sees both: its own folder, and the stock app's when somebody picks it in a dialog. The names are not compared, because
// small and capital letters can mean the same folder: in the stock app's name there is no separator where the fork's ends.
inline size_t user_id_place(const std::string &path, size_t in_stock)
{
    constexpr size_t own = sizeof("Onslicer") - 1, stock = sizeof("BambuStudio") - 1, user = sizeof("/user/") - 1;
    if (in_stock < stock + user)
        return in_stock;
    const size_t end = in_stock - user - stock + own;
    const auto   at  = [&path](size_t i) { return i < path.size() && (path[i] == '/' || path[i] == '\\'); };
    return at(end) && at(end + user - 1) ? end + user : in_stock;
}

} // namespace Onslicer

#endif
