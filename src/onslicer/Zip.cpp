#include "Zip.hpp"

#include "Files.hpp"

#include "libslic3r/miniz_extension.hpp"

#include <algorithm>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/operations.hpp>
#include <set>

namespace Onslicer {

static mz_zip_archive *zip(void *p) { return static_cast<mz_zip_archive *>(p); }

ZipReader::ZipReader(const std::string &path) : m_path(path), m_data(read_file(path))
{
    auto *archive = new mz_zip_archive;
    mz_zip_zero_struct(archive);
    m_zip = archive;
    if (!mz_zip_reader_init_mem(archive, m_data.data(), m_data.size(), 0)) {
        delete archive;
        m_zip = nullptr;
        throw Error("cannot open the archive");
    }
    const mz_uint count = mz_zip_reader_get_num_files(archive);
    m_names.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        std::string name(mz_zip_reader_get_filename(archive, i, nullptr, 0), '\0');
        if (!name.empty()) {
            mz_zip_reader_get_filename(archive, i, name.data(), mz_uint(name.size()));
            name.pop_back();
        }
        m_index.emplace(name, int(i)); // the first one of a name counts
        m_index_any_case.emplace(boost::algorithm::to_lower_copy(name), int(i));
        m_names.push_back(std::move(name));
    }
}

ZipReader::~ZipReader()
{
    if (m_zip) {
        mz_zip_reader_end(zip(m_zip));
        delete zip(m_zip);
    }
}

int ZipReader::find(const std::string &name) const
{
    const auto exact = m_index.find(name);
    return exact == m_index.end() ? find_any_case(name) : exact->second;
}

int ZipReader::find_any_case(const std::string &name) const
{
    const auto first = m_index_any_case.find(boost::algorithm::to_lower_copy(name));
    return first == m_index_any_case.end() ? -1 : first->second;
}

size_t ZipReader::size(const std::string &name) const
{
    const int index = find(name);
    if (index < 0)
        throw Error("the archive has no entry " + name);
    return size(size_t(index));
}

size_t ZipReader::size(size_t index) const
{
    mz_zip_archive_file_stat stat;
    if (!mz_zip_reader_file_stat(zip(m_zip), mz_uint(index), &stat))
        throw Error("cannot read the entry " + m_names.at(index));
    return size_t(stat.m_uncomp_size);
}

std::string ZipReader::read(const std::string &name) const
{
    const int index = find(name);
    if (index < 0)
        throw Error("the archive has no entry " + name);
    return read(size_t(index));
}

std::string ZipReader::read(size_t index) const
{
    const std::string       &name = m_names.at(index);
    mz_zip_archive_file_stat stat;
    if (!mz_zip_reader_file_stat(zip(m_zip), mz_uint(index), &stat))
        throw Error("cannot read the entry " + name);
    // Deflate makes nothing smaller than 1/1032. A file that says otherwise would use up the memory before it is found out.
    if (stat.m_comp_size > m_data.size() || stat.m_uncomp_size / 1100 > stat.m_comp_size)
        throw Error("the archive is damaged at the entry " + name);
    std::string out(size_t(stat.m_uncomp_size), '\0');
    if (!out.empty() && !mz_zip_reader_extract_to_mem(zip(m_zip), mz_uint(index), out.data(), out.size(), 0))
        throw Error("cannot unpack the entry " + name);
    return out;
}

void rewrite_zip(const ZipReader &source, const std::string &destination, const ZipChanges &changes)
{
    mz_zip_archive out;
    mz_zip_zero_struct(&out);
    if (!Slic3r::open_zip_writer(&out, destination))
        throw Error("cannot create the output file");
    struct Guard
    {
        mz_zip_archive *archive;
        std::string     path;
        ~Guard()
        {
            if (archive) {
                Slic3r::close_zip_writer(archive);
                boost::system::error_code ec;
                boost::filesystem::remove(path, ec);
            }
        }
    } guard{ &out, destination };

    auto put = [&out](const std::string &name, const std::string &data) {
        if (!mz_zip_writer_add_mem(&out, name.c_str(), data.data(), data.size(), mz_uint(MZ_DEFAULT_COMPRESSION)))
            throw Error("cannot write the entry " + name);
    };

    const std::set<std::string> removed(changes.remove.begin(), changes.remove.end());
    std::set<std::string>       replaced;
    for (size_t i = 0; i < source.m_names.size(); ++i) {
        const std::string &name = source.m_names[i];
        if (removed.count(name) || changes.add.count(name))
            continue;
        if (const auto it = changes.replace.find(name); it != changes.replace.end()) {
            put(name, it->second);
            replaced.insert(name);
        } else if (!mz_zip_writer_add_from_zip_reader(&out, zip(source.m_zip), mz_uint(i)))
            throw Error("cannot copy the entry " + name);
    }
    if (replaced.size() != changes.replace.size())
        throw Error("an entry to replace is not in the archive");
    for (const auto &[name, data] : changes.add)
        put(name, data);
    if (!mz_zip_writer_finalize_archive(&out))
        throw Error("cannot finish the output file");
    guard.archive = nullptr;
    if (!Slic3r::close_zip_writer(&out)) {
        boost::system::error_code ec;
        boost::filesystem::remove(destination, ec);
        throw Error("cannot close the output file");
    }
}

} // namespace Onslicer
