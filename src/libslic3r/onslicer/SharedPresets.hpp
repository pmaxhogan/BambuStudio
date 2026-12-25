#ifndef slic3r_onslicer_SharedPresets_hpp_
#define slic3r_onslicer_SharedPresets_hpp_

// In shared mode the folder with the user presets belongs to the official app: <data_dir>/user is a link to it. That app
// may be running, may be writing a file at this moment, and may be newer than this one. So nothing that the fork does by
// itself may delete or change a preset file there. Upstream does both: it deletes files that it cannot read, and rewrites
// some of the others while it loads them.
//
// Allowed: files that the fork made in this session, and what the user does to a preset here (PresetEdit). In the second
// case a copy of the file as it was goes to <data_dir>/onslicer/replaced-presets first.
//
// Shared means that <data_dir>/user is a link. This looks at the folder each time, so it does not matter how the app was
// started: --datadir does not pass the place where the link is made. Without a link none of this has an effect.

#include <boost/filesystem.hpp>

#include <string>

namespace Slic3r { namespace Onslicer {

bool presets_shared();

// The user saves, deletes or imports a preset.
class PresetEdit
{
public:
    PresetEdit();
    ~PresetEdit();
    PresetEdit(const PresetEdit &)            = delete;
    PresetEdit &operator=(const PresetEdit &) = delete;
};

// Before a preset file (.json) or the .info file next to it is written or removed. False: leave it alone.
bool may_change_preset(const std::string &file);

// Instead of a folder below <data_dir>/user that upstream empties and fills while it exports or imports presets. The official
// app uses the same folders for the same purpose, so in shared mode this is one below <data_dir>/onslicer.
boost::filesystem::path preset_temp_folder(const boost::filesystem::path &usual);

// boost::filesystem for PresetCollection::load_presets(), where remove() asks first.
namespace preset_fs {
using namespace boost::filesystem;
bool remove(const boost::filesystem::path &file);
} // namespace preset_fs

}} // namespace Slic3r::Onslicer

#endif
