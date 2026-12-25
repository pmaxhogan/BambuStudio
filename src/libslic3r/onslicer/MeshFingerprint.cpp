#include "MeshFingerprint.hpp"

#include "libslic3r/TriangleMesh.hpp"

#include <boost/nowide/fstream.hpp>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <tuple>
#include <vector>

namespace Slic3r { namespace Recut {

std::string triangle_set_hash(const indexed_triangle_set &its)
{
    static_assert(sizeof(float) == 4, "the hash is about the bytes of floats");
    using Bytes = std::array<unsigned char, 36>;
    std::vector<Bytes> rows(its.indices.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        std::array<std::array<unsigned char, 12>, 3> corners;
        for (int k = 0; k < 3; ++k)
            for (int axis = 0; axis < 3; ++axis) {
                uint32_t bits;
                std::memcpy(&bits, &its.vertices[its.indices[i][k]][axis], 4);
                for (int b = 0; b < 4; ++b) // little-endian on every machine
                    corners[size_t(k)][size_t(axis * 4 + b)] = (unsigned char) (bits >> (8 * b));
            }
        const size_t first = size_t(std::min_element(corners.begin(), corners.end()) - corners.begin());
        for (size_t k = 0; k < 3; ++k)
            std::copy(corners[(first + k) % 3].begin(), corners[(first + k) % 3].end(), rows[i].begin() + long(12 * k));
    }
    std::sort(rows.begin(), rows.end());
    std::string data;
    data.reserve(rows.size() * 36);
    for (const Bytes &row : rows)
        data.append(reinterpret_cast<const char *>(row.data()), row.size());
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest;
    SHA256(reinterpret_cast<const unsigned char *>(data.data()), data.size(), digest.data());
    std::string out;
    for (size_t i = 0; i < 16; ++i) {
        out += "0123456789abcdef"[digest[i] >> 4];
        out += "0123456789abcdef"[digest[i] & 15];
    }
    return out;
}

// The triangles of a binary STL file without any repair, or else what the import makes of the file.
static indexed_triangle_set raw_triangles(const std::string &data, const indexed_triangle_set &imported)
{
    uint32_t          count = 0;
    for (int b = 0; data.size() > 84 && b < 4; ++b)
        count |= uint32_t((unsigned char) data[size_t(80 + b)]) << (8 * b);
    if (count == 0 || data.size() != 84 + size_t(count) * 50)
        return imported;
    indexed_triangle_set out;
    out.vertices.resize(size_t(count) * 3);
    for (size_t v = 0; v < out.vertices.size(); ++v) {
        for (int axis = 0; axis < 3; ++axis) {
            uint32_t bits = 0;
            for (int b = 0; b < 4; ++b)
                bits |= uint32_t((unsigned char) data[84 + v / 3 * 50 + 12 + v % 3 * 12 + size_t(axis * 4 + b)]) << (8 * b);
            std::memcpy(&out.vertices[v][axis], &bits, 4);
        }
        if (v % 3 == 0)
            out.indices.emplace_back(int(v), int(v + 1), int(v + 2));
    }
    return out;
}

nlohmann::ordered_json mesh_fingerprint(const std::string &stl_file)
{
    TriangleMesh            mesh;
    boost::nowide::ifstream stream(stl_file, std::ios::binary);
    if (!stream || !mesh.ReadSTLFile(stl_file.c_str()) || mesh.empty())
        return {};
    const std::string          data((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    const indexed_triangle_set file = raw_triangles(data, mesh.its);
    // As the import does it.
    indexed_triangle_set local = mesh.its;
    const Vec3f          by    = -mesh.bounding_box().center().cast<float>();
    for (stl_vertex &v : local.vertices)
        v += by;

    std::vector<stl_vertex> vertices = file.vertices;
    std::sort(vertices.begin(), vertices.end(), [](const stl_vertex &a, const stl_vertex &b) { return std::make_tuple(a.x(), a.y(), a.z()) < std::make_tuple(b.x(), b.y(), b.z()); });
    const auto    last = std::unique(vertices.begin(), vertices.end());
    double        area = 0;
    BoundingBoxf3 box;
    for (const stl_triangle_vertex_indices &t : file.indices) {
        const Vec3d a = file.vertices[t[0]].cast<double>(), b = file.vertices[t[1]].cast<double>(), c = file.vertices[t[2]].cast<double>();
        area += (b - a).cross(c - a).norm() / 2;
        for (const Vec3d &corner : { a, b, c })
            box.merge(corner);
    }
    const auto list = [](const Vec3d &v) { return nlohmann::json::array({ v.x() + 0., v.y() + 0., v.z() + 0. }); }; // no -0
    return { { "algo", "tri-set/1" }, { "cad", triangle_set_hash(file) }, { "local", triangle_set_hash(local) }, { "tris", file.indices.size() }, { "verts", size_t(last - vertices.begin()) },
             { "volume", std::abs(double(mesh.volume())) }, { "area", area }, { "bbox_min", list(box.min) }, { "bbox_max", list(box.max) } };
}

}} // namespace Slic3r::Recut
