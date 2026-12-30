#ifndef ONSLICER_FIXTURES_HPP
#define ONSLICER_FIXTURES_HPP

// Small projects made of text, so that every number in them is known.
#include "onslicer/Files.hpp"
#include "onslicer/Geometry.hpp"
#include "onslicer/Project.hpp"

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <boost/filesystem.hpp>
#include <memory>

namespace Fixtures {

using namespace Slic3r;
using namespace Onslicer;

// A prism over a polygon whose triangles are given.
inline indexed_triangle_set prism(const std::vector<Vec2f> &outline, const std::vector<Vec3i> &faces, float z0, float z1)
{
    indexed_triangle_set out;
    const int            n = int(outline.size());
    for (const float z : { z0, z1 })
        for (const Vec2f &p : outline)
            out.vertices.emplace_back(p.x(), p.y(), z);
    for (const Vec3i &f : faces) {
        out.indices.emplace_back(f[0], f[2], f[1]);
        out.indices.emplace_back(f[0] + n, f[1] + n, f[2] + n);
    }
    for (int i = 0; i < n; ++i) {
        const int k = (i + 1) % n;
        out.indices.emplace_back(i, k, k + n);
        out.indices.emplace_back(i, k + n, i + n);
    }
    return out;
}

// An L with its corner at (x, y, z): nothing about it is symmetric. The long arm has the length `arm`.
inline indexed_triangle_set bracket(float arm = 40, float height = 10, const Vec3f &at = Vec3f(3, 5, 7))
{
    const float x = at.x(), y = at.y();
    return prism({ { x, y }, { x + arm, y }, { x + arm, y + 6 }, { x + 8, y + 6 }, { x + 8, y + 25 }, { x, y + 25 } }, { { 0, 1, 3 }, { 1, 2, 3 }, { 0, 3, 5 }, { 3, 4, 5 } }, at.z(), at.z() + height);
}

inline indexed_triangle_set block(const Vec3f &low, const Vec3f &high)
{
    return prism({ { low.x(), low.y() }, { high.x(), low.y() }, { high.x(), high.y() }, { low.x(), high.y() } }, { { 0, 1, 2 }, { 0, 2, 3 } }, low.z(), high.z());
}

// All of the triangles share one edge, and every second one is wound the other way.
inline indexed_triangle_set fan(int faces)
{
    indexed_triangle_set out;
    out.vertices = { Vec3f(0, 0, 0), Vec3f(0, 0, 10) };
    for (int i = 0; i < faces; ++i) {
        const double at = 2. * PI * i / faces;
        out.vertices.emplace_back(float(20. * std::cos(at)), float(20. * std::sin(at)), 5.f);
        out.indices.emplace_back(i % 2, 1 - i % 2, i + 2);
    }
    return out;
}
constexpr int TooMany = 8000; // 16 million pairs

inline Vec3d center_of(const indexed_triangle_set &its) { return box_of(its).center(); }

inline Transform3d place(const Vec3d &offset, const Vec3d &degrees = Vec3d::Zero(), const Vec3d &scale = Vec3d::Ones())
{
    return Geometry::assemble_transform(offset, degrees * M_PI / 180., scale);
}

struct FixturePart
{
    std::string          name;
    indexed_triangle_set its; // in the file, not centered
    Transform3d          transform = Transform3d::Identity();
    std::string          type      = "normal_part";
    std::string          triangle_attributes; // of the first triangle
    int                  shares_mesh_of = -1; // a part of the same object
    bool                 has_source     = true; // not after a split in the app
};

struct FixtureObject
{
    std::string              name;
    std::vector<FixturePart> parts;
    std::vector<Transform3d> copies;
};

class Folder
{
public:
    std::string file(const std::string &name) const { return m_folder.path() + "/" + name; }
    std::string folder(const std::string &name) const
    {
        boost::filesystem::create_directories(file(name));
        return file(name);
    }
    std::string stl(const std::string &name, const indexed_triangle_set &its, const std::string &sub = "new") const
    {
        const std::string path = folder(sub) + "/" + name;
        if (!its_write_stl_binary(path.c_str(), "", its))
            throw Error("cannot write the fixture");
        return path;
    }

private:
    TempFolder m_folder;
};

// The print settings of a complete project, see check_settings().
inline const char *settings_json()
{
    return R"({"version":"02.09.02.62","name":"project_settings","from":"project","printer_settings_id":"Test Printer","print_settings_id":"Test Process","filament_settings_id":["Test Filament"],"filament_colour":["#00AE42"],"filament_type":["PLA"],)"
           R"("printable_area":["0x0","200x0","200x200","0x200"],"printable_height":"200","layer_height":"0.16","filament_diameter":["1.75"],"nozzle_diameter":["0.4"]})";
}

inline void write_zip(const std::string &path, const std::map<std::string, std::string> &entries)
{
    // An empty archive to start from.
    const std::string empty = path + ".empty";
    write_file(empty, std::string("PK\x05\x06", 4) + std::string(18, '\0'));
    ZipChanges changes;
    changes.add = entries;
    rewrite_zip(ZipReader(empty), path, changes);
    boost::filesystem::remove(empty);
}

// Stored offsets are right unless `offset_error` says otherwise.
inline std::string make_project(const Folder &folder, const std::string &name, const std::vector<FixtureObject> &objects, std::map<std::string, std::string> extra = {}, const std::string &assemble = {},
                                const Vec3d &offset_error = Vec3d::Zero())
{
    const std::string head = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
                             "xmlns:BambuStudio=\"http://schemas.bambulab.com/package/2021\" xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\" requiredextensions=\"p\">\n"
                             " <metadata name=\"Application\">BambuStudio-02.09.02.62</metadata>\n <metadata name=\"BambuStudio:3mfVersion\">1</metadata>\n <metadata name=\"Title\">A &amp; B</metadata>\n";
    std::string resources, build, config, plate, rels;
    std::map<std::string, std::string> entries;
    int id = 1;
    for (size_t o = 0; o < objects.size(); ++o) {
        const FixtureObject &object = objects[o];
        const std::string    entry  = "3D/Objects/object_" + std::to_string(o + 1) + ".model";
        std::string          meshes, components, parts;
        std::vector<int>     ids;
        size_t               faces = 0;
        for (const FixturePart &part : object.parts) {
            const Vec3d          c   = center_of(part.its);
            indexed_triangle_set its = part.its;
            for (stl_vertex &v : its.vertices)
                v -= c.cast<float>();
            const std::string count = std::to_string(its.indices.size());
            faces += its.indices.size();
            if (part.shares_mesh_of >= 0)
                ids.push_back(ids[size_t(part.shares_mesh_of)]);
            else {
                ids.push_back(id++);
                std::string xml = mesh_to_xml(its);
                if (!part.triangle_attributes.empty())
                    xml.insert(xml.find("/>", xml.find("<triangle ")), " " + part.triangle_attributes);
                meshes += "  <object id=\"" + std::to_string(ids.back()) + "\" type=\"model\">\n   <mesh>" + xml + "</mesh>\n  </object>\n";
            }
            components += "    <component p:path=\"/" + entry + "\" objectid=\"" + std::to_string(ids.back()) + "\" transform=\"" + matrix_to_3mf(part.transform) + "\"/>\n";
            parts += "    <part id=\"" + std::to_string(ids.back()) + "\" subtype=\"" + part.type + "\" uuid=\"guid-" + object.name + "-" + std::to_string(ids.size() - 1) + "\">\n      <metadata key=\"name\" value=\"" + Onslicer::xml_escape(part.name) +
                     "\"/>\n      <metadata key=\"matrix\" value=\"" + matrix_to_config(part.transform) + "\"/>\n" +
                     (!part.has_source ? "" : "      <metadata key=\"source_file\" value=\"" + Onslicer::xml_escape(part.name) +
                     "\"/>\n      <metadata key=\"source_object_id\" value=\"0\"/>\n      <metadata key=\"source_volume_id\" value=\"0\"/>\n      <metadata key=\"source_offset_x\" value=\"" + std::to_string(c.x() + offset_error.x()) +
                     "\"/>\n      <metadata key=\"source_offset_y\" value=\"" + std::to_string(c.y() + offset_error.y()) + "\"/>\n      <metadata key=\"source_offset_z\" value=\"" + std::to_string(c.z() + offset_error.z()) + "\"/>\n") +
                     "      <metadata key=\"wall_loops\" value=\"5\"/>\n      <mesh_stat face_count=\"" + count + "\" edges_fixed=\"0\" degenerate_facets=\"0\" facets_removed=\"0\" facets_reversed=\"0\" backwards_edges=\"0\"/>\n    </part>\n";
        }
        const std::string object_id = std::to_string(id++);
        resources += "  <object id=\"" + object_id + "\" type=\"model\">\n   <components>\n" + components + "   </components>\n  </object>\n";
        config += "  <object id=\"" + object_id + "\">\n    <metadata key=\"name\" value=\"" + object.name + "\"/>\n    <metadata key=\"extruder\" value=\"1\"/>\n    <metadata key=\"sparse_infill_density\" value=\"42%\"/>\n    <metadata face_count=\"" +
                  std::to_string(faces) + "\"/>\n" + parts + "  </object>\n";
        for (size_t i = 0; i < object.copies.size(); ++i) {
            build += "  <item objectid=\"" + object_id + "\" transform=\"" + matrix_to_3mf(object.copies[i]) + "\" printable=\"1\"/>\n";
            plate += "    <model_instance>\n      <metadata key=\"object_id\" value=\"" + object_id + "\"/>\n      <metadata key=\"instance_id\" value=\"" + std::to_string(i) + "\"/>\n      <metadata key=\"identify_id\" value=\"" +
                     std::to_string(100 + 10 * o + i) + "\"/>\n    </model_instance>\n";
        }
        entries[entry] = head + " <resources>\n" + meshes + " </resources>\n <build/>\n</model>\n";
        rels += " <Relationship Target=\"/" + entry + "\" Id=\"rel-" + std::to_string(o + 1) + "\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n";
    }
    const std::string rels_head = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n";
    entries["_rels/.rels"]      = rels_head + " <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n</Relationships>\n";
    entries["3D/_rels/3dmodel.model.rels"]      = rels_head + rels + "</Relationships>\n";
    entries["3D/3dmodel.model"]                 = head + " <resources>\n" + resources + " </resources>\n <build>\n" + build + " </build>\n</model>\n";
    entries["Metadata/project_settings.config"] = settings_json();
    entries["Metadata/model_settings.config"]   = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config>\n" + config + "  <plate>\n    <metadata key=\"plater_id\" value=\"1\"/>\n    <metadata key=\"plater_name\" value=\"\"/>\n    <metadata key=\"gcode_file\" value=\"\"/>\n" +
                                                plate + "  </plate>\n" + (assemble.empty() ? "" : "  <assemble>\n" + assemble + "  </assemble>\n") + "</config>\n";
    for (const auto &[key, value] : extra)
        entries[key] = value;
    write_zip(folder.file(name), entries);
    return folder.file(name);
}

// The project as the app loads it.
class Loaded
{
    TempFolder m_scratch; // first, so that it goes last

public:
    Model              model;
    DynamicPrintConfig config;

    ~Loaded() { model.set_backup_path("detach"); } // or a thread in the background deletes the folder too, see LoadedProject
    explicit Loaded(const std::string &path)
    {
        set_temporary_dir(m_scratch.path());
        ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::EnableSilent);
        PlateDataPtrs             plates;
        std::vector<Preset *>     presets;
        bool                      is_bambu = false;
        Semver                    version;
        if (!load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bambu, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::LoadAuxiliary) || !is_bambu)
            throw Error("the app can not load " + path);
        release_PlateData_list(plates);
        for (Preset *preset : presets)
            delete preset;
    }

    // Where a point of the mesh file is on the plate, or in the assembly view. The file is centered on import.
    Vec3d world(size_t object, size_t part, size_t copy, const indexed_triangle_set &file, const Vec3d &point) const
    {
        const ModelObject &o = *model.objects[object];
        return o.instances[copy]->get_matrix() * (o.volumes[part]->get_matrix() * Vec3d(point - center_of(file)));
    }
    Vec3d assembled(size_t object, size_t part, size_t copy, const indexed_triangle_set &file, const Vec3d &point) const
    {
        const ModelObject &o = *model.objects[object];
        const ModelVolume &v = *o.volumes[part];
        const Transform3d  m = v.is_assemble_initialized() ? v.get_assemble_transformation().get_matrix() : v.get_matrix();
        return o.instances[copy]->get_assemble_transformation().get_matrix() * (m * Vec3d(point - center_of(file)));
    }
    double lowest(size_t object, size_t copy) const
    {
        const ModelObject &o   = *model.objects[object];
        double             out = 1e9;
        for (const ModelVolume *v : o.volumes)
            if (v->is_model_part())
                out = std::min(out, box_of(v->mesh().its, o.instances[copy]->get_matrix() * v->get_matrix()).min.z());
        return out;
    }
};

inline std::map<std::string, std::string> contents(const std::string &path)
{
    std::map<std::string, std::string> out;
    const ZipReader                    zip(path);
    for (const std::string &name : zip.names())
        out[name] = zip.read(name);
    return out;
}

inline std::vector<std::string> changed_entries(const std::string &before, const std::string &after)
{
    const auto               a = contents(before), b = contents(after);
    std::vector<std::string> out;
    for (const auto &[name, data] : a)
        if (const auto it = b.find(name); it == b.end())
            out.push_back("-" + name);
        else if (it->second != data)
            out.push_back(name);
    for (const auto &[name, data] : b)
        if (!a.count(name))
            out.push_back("+" + name);
    std::sort(out.begin(), out.end());
    return out;
}

inline Transform3d on_bed(const indexed_triangle_set &its, Transform3d pose, const Transform3d &part = Transform3d::Identity())
{
    indexed_triangle_set centered = its;
    for (stl_vertex &v : centered.vertices)
        v -= center_of(its).cast<float>();
    pose.translation().z() -= box_of(centered, pose * part).min.z();
    return pose;
}

} // namespace Fixtures

#endif
