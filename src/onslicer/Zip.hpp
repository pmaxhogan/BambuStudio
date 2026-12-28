#ifndef ONSLICER_ZIP_HPP
#define ONSLICER_ZIP_HPP

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace Onslicer {

struct Error : std::runtime_error
{
    using std::runtime_error::runtime_error;
    virtual const char *code() const { return "error"; } // for programs
};
struct ProjectChangedError : Error
{
    ProjectChangedError() : Error("the project was changed by someone else in the meantime") {}
    const char *code() const override { return "project-changed"; }
};
struct ProjectOpenError : Error
{
    ProjectOpenError() : Error("Bambu Studio has just opened this project") {}
    const char *code() const override { return "project-open"; }
};

// Entries of an archive in their stored order. The archive is in memory and not open, or Windows would not let anybody
// put a new file in its place.
class ZipReader
{
public:
    explicit ZipReader(const std::string &path);
    ~ZipReader();
    ZipReader(const ZipReader &)            = delete;
    ZipReader &operator=(const ZipReader &) = delete;

    const std::vector<std::string> &names() const { return m_names; }
    bool                            has(const std::string &name) const { return find(name) >= 0; }
    std::string                     read(const std::string &name) const;
    std::string                     read(size_t index) const; // in names(), which can have a name twice
    size_t                          size(const std::string &name) const; // unpacked
    size_t                          size(size_t index) const;
    const std::string              &path() const { return m_path; }
    // Compares without case when there is no exact match. -1 for none.
    int find(const std::string &name) const;
    int find_any_case(const std::string &name) const; // the first one, also when another one matches exactly

private:
    friend void rewrite_zip(const ZipReader &, const std::string &, const struct ZipChanges &);

    std::string              m_path, m_data;
    std::vector<std::string> m_names;
    std::map<std::string, int> m_index, m_index_any_case; // by name, and by name in lower case
    void                    *m_zip = nullptr;
};

struct ZipChanges
{
    std::map<std::string, std::string> replace; // must exist
    std::map<std::string, std::string> add;     // appended at the end; replaces an entry of the same name
    std::vector<std::string>           remove;

    bool empty() const { return replace.empty() && add.empty() && remove.empty(); }
};

// Copies the archive to a new file. Entries that are not named in the changes keep their compressed bytes,
// their place and their time stamp.
void rewrite_zip(const ZipReader &source, const std::string &destination, const ZipChanges &changes);

} // namespace Onslicer

#endif
