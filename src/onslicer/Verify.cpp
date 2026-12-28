#include "Verify.hpp"

#include "Files.hpp"
#include "Geometry.hpp"

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/onslicer/Json.hpp"

#include <boost/algorithm/string.hpp>

using namespace Slic3r;

namespace Onslicer {

Expected describe(const Project &project)
{
    Expected                                out;
    std::map<MeshKey, indexed_triangle_set> meshes;
    for (const Object &object : project.objects()) {
        out.boxes.emplace_back(object.instances.size());
        out.triangles.emplace_back();
        for (const Part &part : object.parts) {
            auto mesh = meshes.find(part.mesh);
            if (mesh == meshes.end())
                mesh = meshes.emplace(part.mesh, to_its(project.mesh(part.mesh))).first;
            out.triangles.back().push_back(mesh->second.indices.size());
            for (size_t i = 0; i < object.instances.size(); ++i)
                out.boxes.back()[i].push_back(box_of(mesh->second, object.instances[i].transform * part.transform));
        }
    }
    return out;
}

static void fail(const std::string &what) { throw Error("the written project does not load as planned: " + what); }

// The loader unpacks files with paths in the code page of the process. onslicer-cli has UTF-8 there, by its manifest, but
// Windows before version 1903 does not know that. Then a character that the code page of the PC lacks would become another one.
static void check_code_page(const std::string &path)
{
    if (decode_path(encode_path(path.c_str()).c_str()) != path)
        throw Error("Windows 10 before version 1903 cannot use all characters of this path for temporary files: " + path +
                    "; set TMP to a folder with plain letters in its path");
}

// The limits of parse_json() without the parsing: a text that is within them, but is no JSON, is not refused here.
struct WithinJsonLimits
{
    enum class value_t { discarded };
    bool yes = false;

    explicit WithinJsonLimits(value_t) {}
    static WithinJsonLimits parse(const std::string &, std::nullptr_t, bool)
    {
        WithinJsonLimits out(value_t::discarded);
        out.yes = true;
        return out;
    }
};

// The limits can only be seen in a text whose letters are the bytes. So this one is UTF-8, and does not say that it is not.
static bool is_utf8_data(const std::string &text)
{
    constexpr const char *Space = " \t\r\n";
    const size_t          begin = text.find_first_not_of(Space, text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0);
    if (begin == std::string::npos)
        return true;
    // Every text of XML or JSON starts with a plain letter, and no letter in it is a zero.
    if (const auto letter = static_cast<unsigned char>(text[begin]); letter < ' ' || letter > '~' || text.substr(0, 4).find('\0') != std::string::npos)
        return false;
    if (text.compare(begin, 5, "<?xml") != 0)
        return true;
    const std::string head = text.substr(begin, text.find("?>", begin) - begin);
    const size_t      name = head.find("encoding");
    if (name == std::string::npos)
        return true;
    const size_t quote = head.find_first_not_of(" \t\r\n=", name + 8);
    return quote != std::string::npos && boost::algorithm::iequals(head.substr(quote + 1, head.find(head[quote], quote + 1) - quote - 1), "utf-8");
}

void check_limits(const ZipReader &project)
{
    using namespace boost::algorithm;
    // All of them, by their number: an entry can be there twice. Names count in any case and with both slashes.
    for (size_t i = 0; i < project.names().size(); ++i) {
        const std::string name = replace_all_copy(to_lower_copy(project.names()[i]), "\\", "/");
        const bool        settings = name.find("_settings_") != std::string::npos || name.find("print_setting_") != std::string::npos; // with any ending
        if (!starts_with(name, "metadata/") || (!settings && (ends_with(name, ".gcode") || ends_with(name, ".png"))))
            continue;
        const std::string text  = project.read(i);
        const bool        data  = settings || ends_with(name, ".config") || ends_with(name, ".xml") || ends_with(name, ".json") || ends_with(name, ".rels");
        if (data && !is_utf8_data(text))
            throw Error("the project data is in an encoding that this tool does not read: " + project.names()[i]);
        const size_t      begin = text.find_first_not_of(" \t\r\n\xef\xbb\xbf");
        if (begin != std::string::npos && !(text[begin] == '<' ? is_within_xml_limits(text) : (text[begin] != '{' && text[begin] != '[') || Recut::parse_json<WithinJsonLimits>(text).yes))
            throw Error("the project data is too long or nested too deeply: " + project.names()[i]);
    }
}

LoadedProject::LoadedProject(const std::string &path) : m_leave{ model, temporary_dir() }
{
    check_limits(ZipReader(path));
    check_code_page(m_folder.path());
    set_temporary_dir(m_folder.path());
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::EnableSilent);
    PlateDataPtrs             plates;
    std::vector<Preset *>     presets;
    bool                      is_bambu = false;
    Semver                    version;
    const bool loaded = load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bambu, &version, nullptr,
                                     LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::LoadAuxiliary | LoadStrategy::AddDefaultInstances);
    release_PlateData_list(plates);
    for (Preset *preset : presets)
        delete preset;
    if (!loaded || !is_bambu)
        throw Error("the loader of the app does not accept this project");
}

LoadedProject::Leave::~Leave()
{
    // A model has its folder deleted by a thread in the background. m_folder does it too, and when both are at it, each can
    // fail and the folder stays.
    model.set_backup_path("detach");
    set_temporary_dir(temporary_dir_before);
}

void verify_with_loader(const std::string &path, const Expected &expected)
{
    const LoadedProject       project(path);
    const Model              &model  = project.model;
    const DynamicPrintConfig &config = project.config;
    if (config.empty())
        fail("it has no print settings");
    if (model.objects.size() != expected.boxes.size())
        fail("number of objects");
    for (size_t o = 0; o < model.objects.size(); ++o) {
        const ModelObject &object = *model.objects[o];
        const std::string  name   = "object " + std::to_string(o + 1);
        if (object.instances.size() != expected.boxes[o].size())
            fail("number of copies of " + name);
        if (object.volumes.size() != expected.triangles[o].size())
            fail("number of parts of " + name);
        for (size_t v = 0; v < object.volumes.size(); ++v) {
            const indexed_triangle_set &its = object.volumes[v]->mesh().its;
            if (its.indices.size() != expected.triangles[o][v])
                fail("mesh of part " + std::to_string(v) + " of " + name);
            for (size_t i = 0; i < object.instances.size(); ++i) {
                const BoundingBoxf3  box  = box_of(its, object.instances[i]->get_matrix() * object.volumes[v]->get_matrix());
                const BoundingBoxf3 &plan = expected.boxes[o][i][v];
                if ((box.min - plan.min).cwiseAbs().maxCoeff() > 5e-3 || (box.max - plan.max).cwiseAbs().maxCoeff() > 5e-3)
                    fail("position of part " + std::to_string(v) + " of " + name);
            }
        }
    }
}

} // namespace Onslicer
