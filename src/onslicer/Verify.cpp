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

#include <algorithm>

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

// The place of the first byte that is not a part of valid UTF-8 or that is zero. The limits can only be seen in a text whose
// letters are the bytes.
static size_t first_bad_byte(const std::string &text)
{
    const auto byte = [&text](size_t i) { return static_cast<unsigned char>(text[i]); };
    for (size_t i = 0; i < text.size();) {
        const unsigned c = byte(i);
        if (c > 0 && c < 0x80) {
            ++i;
            continue;
        }
        const size_t more = c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 0;
        if (more == 0 || text.size() - i <= more)
            return i;
        // The second byte has a narrower range after some first ones: no longer forms than needed, no halves of a pair,
        // nothing above 10FFFF.
        const unsigned low = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80, high = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
        if (byte(i + 1) < low || byte(i + 1) > high)
            return i;
        for (size_t k = 2; k <= more; ++k)
            if ((byte(i + k) & 0xC0) != 0x80)
                return i;
        i += more + 1;
    }
    return std::string::npos;
}

namespace {
enum class Kind { Skipped, Other, Data, Xml, Model, Ears };
}

static Kind kind_of(const std::string &entry)
{
    using namespace boost::algorithm;
    // Names count in any case, with both slashes, and with or without one in front.
    const std::string name = trim_left_copy_if(replace_all_copy(to_lower_copy(entry), "\\", "/"), is_any_of("/"));
    if (starts_with(name, "auxiliaries/"))
        return Kind::Skipped;
    if (ends_with(name, ".model"))
        return Kind::Model;
    if (ends_with(name, ".rels"))
        return Kind::Xml;
    if (!starts_with(name, "metadata/"))
        return Kind::Skipped;
    for (const char *preset : { "print_setting_", "process_settings_", "filament_settings_", "machine_settings_" }) // with any ending
        if (starts_with(name, std::string("metadata/") + preset))
            return Kind::Data;
    if (ends_with(name, ".gcode") || ends_with(name, ".png"))
        return Kind::Skipped;
    if (name == "metadata/brim_ear_points.txt")
        return Kind::Ears;
    return ends_with(name, ".xml") || name == "metadata/model_settings.config" ? Kind::Xml : ends_with(name, ".config") || ends_with(name, ".json") ? Kind::Data : Kind::Other;
}

static void refuse(const ZipReader &project, size_t index, const std::string &what) { throw Error("the project data " + what + ": " + project.names()[index]); }

static std::string over(unsigned long long found, unsigned long long limit, const std::string &unit = {}) { return " (" + std::to_string(found) + unit + ", the limit is " + std::to_string(limit) + ")"; }

void check_name(const std::string &name, const std::string &what)
{
    if (name.size() > MaxNameBytes)
        throw Error(what + " is too long" + over(name.size(), MaxNameBytes));
}

// From the directory of the archive, so before anything is unpacked.
static size_t checked_size(const ZipReader &project, size_t index, unsigned long long limit = MaxXmlBytes)
{
    const size_t size = project.size(index);
    if (size > limit)
        refuse(project, index, "is too long" + over(size, limit, " bytes"));
    return size;
}

BrimEarLine brim_ear_line(std::string_view line)
{
    if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
    const size_t bar = line.find('|');
    return bar == std::string_view::npos ? BrimEarLine{ line, {} } : BrimEarLine{ line.substr(0, bar + 1), line.substr(bar + 1) };
}

// "object_id=12|", as an update looks for it. With another spelling it would not find the line.
static bool has_object_number(std::string_view start)
{
    static constexpr std::string_view Key = "object_id=";
    if (start.substr(0, Key.size()) != Key)
        return false;
    const std::string_view number = start.substr(Key.size(), start.size() - Key.size() - 1);
    return !number.empty() && number.size() < 10 && number.front() != '0' && number.find_first_not_of("0123456789") == std::string_view::npos;
}

// An ear has 4 values in version 0 and 5 in version 1. Without a version in the first line it is version 0.
static std::string ears_problem(const std::string &text)
{
    static const std::string Version = "brim_points_format_version=";
    size_t                   columns = 4, number = 0;
    for (size_t begin = 0; begin < text.size();) {
        const size_t           end  = std::min(text.find('\n', begin), text.size());
        const std::string_view line = std::string_view(text).substr(begin, end - begin);
        const auto [start, values]  = brim_ear_line(line);
        begin                       = end + 1;
        if (++number == 1 && line.find(Version) != std::string_view::npos) {
            if (start != Version + "0" && start != Version + "1")
                return "has brim ears of a version other than 0 or 1";
            columns = start.back() == '1' ? 5 : 4;
        } else if (boost::algorithm::ends_with(start, "|")) {
            if (values.find('|') != std::string_view::npos)
                return "has brim ears with a second bar in line " + std::to_string(number);
            const bool any_empty = values.empty() || values.front() == ' ' || values.back() == ' ' || values.find("  ") != std::string_view::npos;
            if (any_empty || size_t(std::count(values.begin(), values.end(), ' ') + 1) % columns != 0)
                return "has a brim ear without all of its values in line " + std::to_string(number);
            if (!has_object_number(start))
                return "has brim ears without the right number of an object in line " + std::to_string(number);
        }
    }
    return {};
}

static void check_text(const ZipReader &project, size_t index, Kind kind, const std::string &text)
{
    if (kind == Kind::Ears) {
        if (const std::string problem = ears_problem(text); !problem.empty())
            refuse(project, index, problem);
        return;
    }
    if (kind == Kind::Skipped || kind == Kind::Other)
        return;
    const size_t begin = text.find_first_not_of(" \t\r\n", text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0);
    if (begin == std::string::npos)
        return;
    const char first = text[begin];
    if (kind == Kind::Data && first > ' ' && first <= '~' && first != '<' && first != '{' && first != '[')
        return; // neither XML nor JSON, for example the settings of another program
    if (const size_t bad = first_bad_byte(text); bad != std::string::npos)
        refuse(project, index, "is not valid UTF-8 at byte " + std::to_string(bad));
    if (const bool xml = kind == Kind::Xml || kind == Kind::Model; xml || first == '<') {
        if (const char *problem = xml_problem(text))
            refuse(project, index, problem);
        if (first != '<') // the parser of this tool would go past it
            refuse(project, index, "is not well-formed XML");
    } else if ((first == '{' || first == '[') && !Recut::parse_json<WithinJsonLimits>(text).yes)
        refuse(project, index, "is nested too deeply, or its brackets do not match");
}

static std::string read_checked(const ZipReader &project, size_t index, Kind kind)
{
    checked_size(project, index, kind == Kind::Model ? MaxModelBytes : MaxXmlBytes);
    std::string text = project.read(index);
    check_text(project, index, kind, text);
    return text;
}

void check_directory(const ZipReader &project)
{
    if (project.names().size() > MaxEntries)
        throw Error("the archive has too many entries" + over(project.names().size(), MaxEntries));
    unsigned long long bytes = 0;
    for (size_t i = 0; i < project.names().size(); ++i)
        if (kind_of(project.names()[i]) == Kind::Model)
            bytes += checked_size(project, i, MaxModelBytes);
    if (bytes > MaxAllModelBytes)
        throw Error("all models together are too long" + over(bytes, MaxAllModelBytes, " bytes"));
}

void check_limits(const ZipReader &project)
{
    check_directory(project);
    size_t count = 0, bytes = 0;
    for (size_t i = 0; i < project.names().size(); ++i)
        if (const Kind kind = kind_of(project.names()[i]); kind != Kind::Skipped && kind != Kind::Model) {
            bytes += checked_size(project, i);
            ++count;
        }
    if (count > MaxDataEntries)
        throw Error("the project has too many entries with data" + over(count, MaxDataEntries));
    if (bytes > MaxDataBytes)
        throw Error("all project data together is too long" + over(bytes, MaxDataBytes, " bytes"));
    for (size_t i = 0; i < project.names().size(); ++i) // by their number, as an entry can be there twice
        if (const Kind kind = kind_of(project.names()[i]); kind != Kind::Skipped && kind != Kind::Other)
            read_checked(project, i, kind);
}

std::string read_checked(const ZipReader &project, const std::string &entry, bool model)
{
    const int index = project.find(entry);
    return index < 0 ? project.read(entry) : read_checked(project, size_t(index), model ? Kind::Model : kind_of(entry)); // the first one throws
}

std::string length_problem(const ZipReader &project, const std::string &entry)
{
    const int index = project.find(entry);
    const size_t size = index < 0 ? 0 : project.size(size_t(index));
    return size > MaxXmlBytes ? "the project data is too long" + over(size, MaxXmlBytes, " bytes") + ": " + entry : std::string();
}

std::string read_data(const ZipReader &project, const std::string &entry)
{
    if (const std::string problem = length_problem(project, entry); !problem.empty())
        throw Error(problem);
    return project.has(entry) ? project.read(entry) : std::string();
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
