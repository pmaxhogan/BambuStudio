// Slices two boxes: the names of objects and plates are written on one line, whatever the G-code flavour is.
#include <catch2/catch.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <algorithm>
#include <regex>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
namespace fs = boost::filesystem;

namespace {

struct Output
{
    std::vector<std::string> lines;
    std::string              file_name; // that the app would propose
    // The lines with this text, without the ones of the settings.
    std::vector<std::string> with(const std::string &text) const
    {
        std::vector<std::string> found;
        for (const std::string &line : lines)
            if (line.find(text) != std::string::npos && line.find("start_gcode") == std::string::npos) found.push_back(line);
        return found;
    }
};

Output slice(GCodeFlavor flavor, bool bbl_printer, const std::string &object_name, const std::string &plate_name, const std::string &material = "PLA")
{
    Model model;
    for (int i = 0; i < 2; ++i) {
        ModelObject *object = model.add_object();
        object->name        = object_name;
        object->add_volume(make_cube(10., 10., 1.));
        object->add_instance()->set_offset(Vec3d(50. + 40. * i, 50., 0.));
        object->ensure_on_bed();
        object->instances.front()->print_volume_state = ModelInstancePVS_Inside;
    }
    // Each setting from its definition: the G-code has all settings, and lists of choices are written by their names.
    DynamicPrintConfig config;
    for (const std::string &key : DynamicPrintConfig::full_print_config().keys())
        config.set_key_value(key, print_config_def.get(key)->create_default_option());
    config.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    config.set_key_value("exclude_object", new ConfigOptionBool(true));
    config.set_key_value("machine_start_gcode", new ConfigOptionString("; plate {plate_name}\n; file {input_filename}\n; base {input_filename_base}\n; type {filament_type[0]} {filament_type[current_extruder]} [filament_type]\n; id {filament_ids[0]}{if filament_type[0]==\"PLA\"}\n; usual{endif}"));
    config.set_key_value("filament_type", new ConfigOptionStrings({ material }));
    config.set_key_value("filament_ids", new ConfigOptionStrings({ material }));
    config.set_key_value("filename_format", new ConfigOptionString("{plate_name} {input_filename_base}.gcode"));
    Print print;
    print.set_plate_origin(Vec3d::Zero()); // the app says for each plate where it begins
    print.set_BBL_Printer(bbl_printer);
    print.set_plate_name(plate_name);
    print.set_status_silent();
    print.apply(model, config);
    print.process();
    struct TempFile
    {
        fs::path path = fs::temp_directory_path() / fs::unique_path("onslicer-names-%%%%-%%%%.gcode");
        ~TempFile() { boost::system::error_code ec; fs::remove(path, ec); }
    } temp;
    GCodeProcessorResult result;
    print.export_gcode(temp.path.string(), &result, nullptr);
    Output       output;
    output.file_name = print.output_filename();
    std::string  line;
    fs::ifstream in(temp.path, std::ios::binary);
    while (std::getline(in, line)) output.lines.push_back(line);
    in.close(); // before the file goes
    return output;
}

// To compare lines: either object can be the first one of a layer. The numbers behind the names only when asked for.
std::vector<std::string> sorted(std::vector<std::string> lines, bool with_numbers)
{
    if (!with_numbers)
        for (std::string &line : lines) line = std::regex_replace(line, std::regex("_id_[0-9]+_copy_[0-9]+$"), "_id_N_copy_N");
    std::sort(lines.begin(), lines.end());
    return lines;
}

// The lines of a G-code with the usual names, as they have to be with the other ones.
std::vector<std::string> renamed(std::vector<std::string> lines, const std::string &object, const std::string &plate)
{
    for (std::string &line : lines)
        for (const auto &[from, to] : { std::pair<std::string, std::string>{ "box one", object }, { "box_one", object }, { "plate one", plate } })
            for (size_t at = line.find(from); at != std::string::npos; at = line.find(from, at + to.size())) line.replace(at, from.size(), to);
    return lines;
}

} // namespace

TEST_CASE("Names are written to the G-code of each flavour on one line", "[gcode_name][gcode_output]")
{
    struct Kind { GCodeFlavor flavor; bool bbl; bool objects_by_name; };
    const Kind kind = GENERATE(Kind{ gcfKlipper, false, true }, Kind{ gcfMarlinLegacy, false, false }, Kind{ gcfKlipper, true, true });
    CAPTURE(int(kind.flavor), kind.bbl);

    const Output usual = slice(kind.flavor, kind.bbl, "box one", "plate one");
    REQUIRE(usual.with("; plate plate one").size() == 1);
    REQUIRE(usual.with("; base box one").size() == 1);
    // Printers that skip objects by their number have only the number there.
    if (kind.bbl) CHECK(usual.with("; printing object ").empty());
    else CHECK(usual.with("; printing object box_one_id_").size() >= 2);
    CHECK(usual.file_name == "plate one box one.gcode");
    std::vector<std::string> with_names;
    for (const std::string &line : usual.lines)
        if (line.find("start_gcode") == std::string::npos && (line.find("box one") != std::string::npos || line.find("box_one") != std::string::npos || line.find("plate one") != std::string::npos))
            with_names.push_back(line);
    CHECK(usual.with("EXCLUDE_OBJECT_DEFINE NAME=box_one_id_").size() == (kind.objects_by_name ? 2 : 0));

    for (const std::string end : { "\n", "\r\n", "\r", "\xC2\x85", "\xE2\x80\xA8" }) {
        const Output output = slice(kind.flavor, kind.bbl, "box" + end + "MARKER", "plate" + end + "MARKER");
        const std::string gap(end == "\r\n" ? 2 : 1, '_');
        INFO("a line end of " << end.size() << " bytes");
        CHECK(output.with("; plate plate" + gap + "MARKER").size() == 1);
        CHECK(output.with("; file box" + gap + "MARKER").size() == 1);
        CHECK(output.with("; base box" + gap + "MARKER").size() == 1);
        CHECK(output.with("EXCLUDE_OBJECT_DEFINE NAME=box" + gap + "MARKER_id_").size() == (kind.objects_by_name ? 2 : 0));
        // The same lines have it as with the usual names, they are the same from end to end, and it never starts one.
        CHECK(sorted(output.with("MARKER"), kind.objects_by_name) == sorted(renamed(with_names, "box" + gap + "MARKER", "plate" + gap + "MARKER"), kind.objects_by_name));
        for (const std::string &line : output.with("MARKER")) CHECK(line.find("MARKER") > 4);
        // The name of the output file has the names as they are.
        if (end.size() == 1) CHECK(output.file_name == "plate" + end + "MARKER box" + end + "MARKER.gcode");
    }
}

TEST_CASE("An object name is one value in the lines that define, start and end an object", "[gcode_name][gcode_output]")
{
    const Output output = slice(gcfKlipper, false, "box;a#b\"c'd\\e f", "plate");
    const std::string name = "NAME=box_a_b_c_d_e_f_id_";
    CHECK(output.with("EXCLUDE_OBJECT_DEFINE " + name).size() == 2);
    CHECK(output.with("EXCLUDE_OBJECT_START " + name).size() >= 2);
    CHECK(output.with("EXCLUDE_OBJECT_START ").size() == output.with("EXCLUDE_OBJECT_START " + name).size());
    CHECK(output.with("EXCLUDE_OBJECT_END " + name).size() >= 2);
    CHECK(output.with("; printing object box_a_b_c_d_e_f_id_").size() >= 2);
    CHECK(output.with("; printing object ").size() == output.with("; printing object box_a_b_c_d_e_f_id_").size());
    CHECK(output.with("EXCLUDE_OBJECT_END ").size() == output.with("EXCLUDE_OBJECT_END " + name).size());
}

TEST_CASE("The type and the id of a filament are written to the G-code on one line", "[gcode_name][gcode_output]")
{
    const Output usual = slice(gcfMarlinLegacy, false, "box", "plate");
    CHECK(usual.with("; type PLA PLA PLA").size() == 1);
    CHECK(usual.with("; id PLA").size() == 1);
    CHECK(usual.with("; usual").size() == 1);

    for (const std::string end : { "\n", "\r\n", "\r", "\xC2\x85", "\xE2\x80\xA8" }) {
        INFO("a line end of " << end.size() << " bytes");
        const std::string one    = "PLA" + std::string(end == "\r\n" ? 2 : 1, '_') + "MARKER";
        const Output      output = slice(gcfMarlinLegacy, false, "box", "plate", "PLA" + end + "MARKER");
        CHECK(output.with("; type " + one + " " + one + " " + one).size() == 1);
        CHECK(output.with("; id " + one).size() == 1);
        for (const std::string &line : output.with("MARKER")) CHECK(line.find("MARKER") > 4);
    }
}
