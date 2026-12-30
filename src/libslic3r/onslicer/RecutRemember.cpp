#include "RecutRemember.hpp"

#include "RecutDetail.hpp"
#include "RecutReload.hpp"

#include <boost/filesystem.hpp>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <tuple>

namespace Slic3r { namespace Recut {

static std::atomic<uint64_t> s_writes { 0 };
static std::atomic<size_t>   s_worked_out { 0 };
void   count_write() { ++s_writes; }
size_t worked_out() { return s_worked_out; }

static std::atomic<size_t> s_looks { 0 };
void   count_look() { ++s_looks; }
size_t looked_at() { return s_looks; }

static std::atomic<size_t> s_used_up { 0 };
void   count_used_up() { ++s_used_up; }
size_t used_up_made() { return s_used_up; }

static std::atomic<size_t> s_taken_apart { 0 }, s_marks { 0 };
void   count_taken_apart() { ++s_taken_apart; }
size_t taken_apart() { return s_taken_apart; }
void   count_marks(size_t bodies) { s_marks += bodies; }
size_t marks_made() { return s_marks; }

static std::atomic<size_t> s_sections { 0 };
void   count_section() { ++s_sections; }
size_t sections_made() { return s_sections; }

static std::atomic<size_t> s_views { 0 };
void   count_view() { ++s_views; }
size_t views_made() { return s_views; }

static std::atomic<size_t> s_links_read { 0 };
void   count_links_read() { ++s_links_read; }
size_t links_read() { return s_links_read; }

static std::atomic<size_t> s_links_known { 0 };
void   count_link_known() { ++s_links_known; }
size_t links_known() { return s_links_known; }

static std::atomic<size_t> s_link_text { 0 };
void   count_link_text(size_t bytes) { s_link_text += bytes; }
size_t link_text_written() { return s_link_text; }

// ---- Keys ----------------------------------------------------------------------------------

static void mix(MeshKey &key, const void *data, size_t size)
{
    const char *at = static_cast<const char *>(data);
    for (size_t i = 0; i < size; i += 8) {
        uint64_t word = 0;
        std::memcpy(&word, at + i, std::min<size_t>(8, size - i));
        key[0] = (key[0] ^ word) * 0x9E3779B97F4A7C15ull;
        key[0] ^= key[0] >> 32;
        key[1] = (key[1] + word) * 0xC2B2AE3D27D4EB4Full;
        key[1] ^= key[1] >> 29;
    }
}
MeshKey mesh_key(const indexed_triangle_set &its)
{
    MeshKey        key { 1, 2 };
    const uint64_t counts[] = { its.vertices.size(), its.indices.size() };
    mix(key, counts, sizeof(counts));
    if (!its.vertices.empty())
        mix(key, its.vertices.data(), its.vertices.size() * sizeof(its.vertices.front()));
    if (!its.indices.empty())
        mix(key, its.indices.data(), its.indices.size() * sizeof(its.indices.front()));
    return key;
}
// Empty when there is no such file.
static std::string file_key(const std::string &path)
{
    std::error_code             ec;
    const std::filesystem::path p(boost::filesystem::path(path).native());
    const auto                  size = std::filesystem::file_size(p, ec);
    if (ec)
        return {};
    const auto time = std::filesystem::last_write_time(p, ec);
    return ec ? std::string() : std::to_string(size) + '|' + std::to_string((long long)(time.time_since_epoch().count())) + '|' + std::to_string(s_writes.load()) + '|' + path;
}

// ---- Answers -------------------------------------------------------------------------------

// Threads can ask at the same time. Then both may work out the same answer.
template<class Key, class Value> class Answers
{
public:
    template<class Work> Value get(const Key &key, Work work)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (const auto it = m_known.find(key); it != m_known.end())
                return it->second;
        }
        const Value                 out = work();
        std::lock_guard<std::mutex> lock(m_mutex);
        ++s_worked_out;
        if (m_known.size() >= 10000)
            m_known.clear();
        m_known.emplace(key, out);
        return out;
    }

private:
    std::mutex           m_mutex;
    std::map<Key, Value> m_known;
};

const MeshKey &Shapes::key(const ModelVolume &v)
{
    const auto [it, added] = m_keys.try_emplace(v.mesh_ptr());
    if (added)
        it->second = mesh_key(v.mesh().its);
    return it->second;
}
Fingerprint Shapes::fingerprint(const ModelVolume &v)
{
    static Answers<MeshKey, Fingerprint> known;
    return known.get(key(v), [&v] { return Recut::fingerprint(v.mesh().its); });
}
static bool is_whole_file(const indexed_triangle_set &mesh, const indexed_triangle_set &file)
{
    // Only for some bodies of a file it would take them apart, and that can be too much work.
    if (mesh.indices.size() != file.indices.size())
        return false;
    const std::optional<Located> at = locate_in_file(mesh, file, Vec3d::Zero());
    return at && at->whole_file;
}
bool Shapes::same(const ModelVolume &a, const ModelVolume &b)
{
    static Answers<std::pair<MeshKey, MeshKey>, bool> known;
    return known.get({ key(a), key(b) }, [&] { return is_whole_file(a.mesh().its, b.mesh().its); });
}

KeptFile::KeptFile(Shapes &shapes, const std::string &path) : m_shapes(shapes), m_path(path), m_key(path.empty() ? std::string() : file_key(path)) {}
// A file that cannot be read now can be readable a moment later, so only what was read is remembered.
namespace { struct NotRead {}; }
static Answers<std::string, bool>                                 s_bodies;
static Answers<std::pair<std::string, MeshKey>, bool>             s_whole;
static Answers<std::tuple<std::string, MeshKey, double>, bool>    s_body;
static Answers<std::pair<std::string, std::string>, bool>         s_solid;

bool KeptFile::is_solid_of(const Solid &solid)
{
    if (!can_be_read())
        return false;
    std::string versions = solid.whole_file ? "whole" : "";
    for (const SolidVersion &v : solid.versions)
        versions += " " + v.id;
    try {
        return s_solid.get({ m_key, versions }, [&] {
            if (!mesh())
                throw NotRead();
            return has_version_of(solid);
        });
    } catch (const NotRead &) {
        return false;
    }
}
bool KeptFile::has_version_of(const Solid &solid)
{
    const indexed_triangle_set file = normalized(*mesh());
    std::set<std::string>      ids { content_id(file) };
    if (!solid.whole_file)
        try {
            for (const indexed_triangle_set &body : split_solid(file))
                ids.insert(content_id(normalized(body)));
        } catch (const TooMuchWork &) {
        }
    return std::any_of(solid.versions.begin(), solid.versions.end(), [&ids](const SolidVersion &v) { return ids.count(v.id) > 0; });
}
const indexed_triangle_set *KeptFile::mesh()
{
    if (!m_read && !m_key.empty()) {
        m_mesh = read_source(m_path);
        ++s_worked_out;
    }
    m_read = true;
    return m_mesh ? &*m_mesh : nullptr;
}

bool KeptFile::has_bodies()
{
    if (m_key.empty())
        return false;
    try {
        return s_bodies.get(m_key, [this] {
            if (!mesh())
                throw NotRead();
            try {
                return split_shells(normalized(*mesh())).size() > 1;
            } catch (const TooMuchWork &) {
                return false; // looked at each second: not again for the same file
            }
        });
    } catch (const NotRead &) {
        return false;
    }
}
bool KeptFile::can_be_read()
{
    if (m_key.empty())
        return false;
    has_bodies();
    return !m_read || m_mesh;
}
bool KeptFile::is_whole(const ModelVolume &v)
{
    if (!can_be_read())
        return false;
    try {
        return s_whole.get({ m_key, m_shapes.key(v) }, [&] {
            if (!mesh())
                throw NotRead();
            return is_whole_file(v.mesh().its, *mesh());
        });
    } catch (const NotRead &) {
        return false;
    }
}
bool KeptFile::has_body(const ModelVolume &v, const Options &options)
{
    if (!can_be_read())
        return false;
    try {
        return s_body.get({ m_key, m_shapes.key(v), options.same_vertex }, [&] {
            if (!mesh())
                throw NotRead();
            try {
                return is_body_of(v, *mesh(), options);
            } catch (const TooMuchWork &) {
                return false;
            }
        });
    } catch (const NotRead &) {
        return false;
    }
}

}} // namespace Slic3r::Recut
