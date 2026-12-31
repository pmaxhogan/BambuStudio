#ifndef slic3r_onslicer_RecutRemember_hpp_
#define slic3r_onslicer_RecutRemember_hpp_

#include "Recut.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace Slic3r { namespace Recut {

// Answers that take long and that follow from the bytes of meshes and files alone. They are remembered as long as the
// program runs. What a project says about its parts (names, guids, records, links) is never part of an answer, and an
// answer never names a part, so nothing in a project can make one wrong. A mesh is known by a hash of all its bytes, as
// some are changed in place. A file is known by its path, size and time, and by how often this program wrote such files.

using MeshKey = std::array<uint64_t, 2>;
MeshKey mesh_key(const indexed_triangle_set &its);

// Each file that write_bytes() wrote or tried to write counts.
void   count_write();
// How many answers had to be worked out so far. For tests.
void   count_worked_out();
size_t worked_out();
// How often a part was looked at, to find its place in the record of cuts or whether it belongs to a link. For tests.
void   count_look();
size_t looked_at();
// How often the disk was asked about one file, when the state of a project was looked at for undo. For tests.
void   count_asked();
size_t files_asked();
// How often a record was gone through for the ids of its pieces. For tests.
void   count_used_up();
size_t used_up_made();
// How often the pieces of a version were taken apart for a split, and how many of these bodies were measured. For tests.
void   count_taken_apart();
size_t taken_apart();
void   count_marks(size_t bodies);
size_t marks_made();
// How many sections of pieces were made. For tests.
void   count_section();
size_t sections_made();
// How often the place of a piece in its cuts was worked out. For tests.
void   count_view();
size_t views_made();
// How often link data was read from its text. For tests.
void   count_links_read();
size_t links_read();
// How many links were looked through for the guids and files that they know. For tests.
void   count_link_known();
size_t links_known();
// How often a guid in a list of the link data, or one that a journal has from there, was looked at. For tests.
void   count_guid_read();
size_t guids_read();
// How many bytes of link data were written as text, also where only the length was wanted. When json_file_text() writes a
// second, shorter text, only that one counts. For tests.
void   count_link_text(size_t bytes);
size_t link_text_written();

// One for each pair of a link without a part and a part that can be its own, see split_off(). One takes up to about 250 bytes.
constexpr size_t MostAnswers = 100000;

// The last `most` answers that were asked for are always known, and never more than twice as many are kept. So a project that
// asks for no more than `most` at each look has them all at the next one.
// Threads can ask at the same time. Then both may work out the same answer.
template<class Key, class Value> class Answers
{
public:
    explicit Answers(size_t most = MostAnswers) : m_most(most) {}
    template<class Work> Value get(const Key &key, Work work)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (const auto it = m_new.find(key); it != m_new.end())
                return it->second;
            if (const auto it = m_old.find(key); it != m_old.end()) {
                const Value out = it->second;
                m_old.erase(it);
                keep(key, out);
                return out;
            }
        }
        const Value                 out = work();
        std::lock_guard<std::mutex> lock(m_mutex);
        count_worked_out();
        keep(key, out);
        return out;
    }
    size_t size()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_new.size() + m_old.size();
    }

private:
    void keep(const Key &key, const Value &value)
    {
        if (m_new.size() >= m_most) {
            m_old.swap(m_new);
            m_new.clear();
        }
        m_new.emplace(key, value);
    }

    const size_t         m_most;
    std::mutex           m_mutex;
    std::map<Key, Value> m_new, m_old; // the old ones go when the new ones are full
};

// The meshes of one look at a project, which does not change meanwhile. Each is hashed once.
class Shapes
{
public:
    Fingerprint fingerprint(const ModelVolume &v);
    // Apart from a shift.
    bool        same(const ModelVolume &a, const ModelVolume &b);

private:
    friend class KeptFile;
    const MeshKey &key(const ModelVolume &v);
    std::map<const TriangleMesh *, MeshKey> m_keys;
};

// A mesh file that the project keeps.
class KeptFile
{
public:
    KeptFile(Shapes &shapes, const std::string &path);
    bool can_be_read();
    bool has_bodies();                                            // more than one
    bool is_whole(const ModelVolume &v);                          // the mesh of the volume is the whole file, apart from a shift
    bool has_body(const ModelVolume &v, const Options &options);  // it is one of several bodies, or some of them
    bool is_solid_of(const Solid &solid);                         // one version of the recorded solid is this file, or one body of it

private:
    const indexed_triangle_set *mesh();
    bool                        has_version_of(const Solid &solid);
    Shapes &                            m_shapes;
    std::string                         m_path, m_key;            // no key: there is no file
    std::optional<indexed_triangle_set> m_mesh;
    bool                                m_read { false };
};

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutRemember_hpp_
