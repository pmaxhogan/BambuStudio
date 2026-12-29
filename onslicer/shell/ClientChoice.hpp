#ifndef onslicer_shell_ClientChoice_hpp_
#define onslicer_shell_ClientChoice_hpp_

// What the user chose as the app's name and user agent, in the fork's own settings: section "client". See
// src/slic3r/GUI/onslicer/ClientName.hpp, also for the warning. Only a header: it needs ForkSettings.cpp.

#include "UserAgent.hpp"
#include "onslicer/handoff/ForkSettings.hpp"

#include <boost/filesystem/path.hpp>

#include <string>

namespace Slic3r { namespace Onslicer {

constexpr const char *ClientSection  = "client";
constexpr const char *ClientNameKey  = "name";
constexpr const char *ClientAgentKey = "user_agent";

// Empty when the user chose nothing, or when the file has a text that cannot be sent.
inline std::string client_choice(const boost::filesystem::path &data_dir, const char *key)
{
    return client_text(ForkSettings(data_dir).get(ClientSection, key, ""), "");
}

// Saves what is in the field. An empty field, or one with spaces only, is a choice, too. A text that cannot be sent is not:
// then the choice before stays.
inline void save_client_choice(const boost::filesystem::path &data_dir, const char *key, const std::string &field)
{
    const std::string before = client_choice(data_dir, key);
    const std::string now    = client_text(field, field.find_first_not_of(' ') == std::string::npos ? "" : before);
    if (now != before)
        ForkSettings(data_dir).set(ClientSection, key, now);
}

inline ClientName chosen_client_name(const boost::filesystem::path &data_dir, const ClientName &defaults)
{
    return { client_text(client_choice(data_dir, ClientNameKey), defaults.name), client_text(client_choice(data_dir, ClientAgentKey), defaults.user_agent) };
}

}} // namespace Slic3r::Onslicer

#endif
