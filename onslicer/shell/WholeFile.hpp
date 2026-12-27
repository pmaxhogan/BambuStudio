#ifndef ONSLICER_WHOLE_FILE_HPP
#define ONSLICER_WHOLE_FILE_HPP

#include <string>

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>

namespace Onslicer {

// Writes beside the file and puts the new one in its place at the end. When that does not work, for example on a full
// disk, the old file is as it was. True when the new text is there.
inline bool write_whole_file(const boost::filesystem::path &file, const std::string &text)
{
    namespace fs = boost::filesystem;
    const fs::path            temporary = file.string() + ".new";
    boost::system::error_code ec;
    {
        boost::nowide::ofstream out(temporary.string(), std::ios::binary | std::ios::trunc);
        out.write(text.data(), std::streamsize(text.size()));
        out.close();
        if (!out)
            ec = boost::system::errc::make_error_code(boost::system::errc::io_error);
    }
    if (!ec)
        fs::rename(temporary, file, ec);
    if (!ec)
        return true;
    boost::system::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
}

} // namespace Onslicer

#endif
