// Reads the upstream sources: after a merge, is every way to start a print still rerouted, and is the filament sync
// still untouched?
#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace fs = boost::filesystem;

namespace {

std::string read(const std::string &file)
{
    fs::ifstream in(fs::path(ONSLICER_SOURCE_DIR) / "src/slic3r" / file, std::ios::binary);
    std::string  text((std::istreambuf_iterator<char>(in)), {});
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end()); // git may write CRLF on Windows
    INFO(file);
    REQUIRE_FALSE(text.empty());
    return text;
}

// The bodies of all functions whose definition starts a line with `head`.
std::vector<std::string> bodies(const std::string &text, const std::string &head)
{
    std::vector<std::string> out;
    for (size_t at = text.find("\n" + head); at != std::string::npos; at = text.find("\n" + head, at + 1)) {
        const size_t open = text.find("\n{", at), end = text.find("\n}", at);
        if (open != std::string::npos && end != std::string::npos && open < end)
            out.push_back(text.substr(open, end - open));
    }
    return out;
}

// Without comments. What looks like one inside of a string or a character stays.
std::string without_comments(const std::string &code)
{
    std::string out;
    for (size_t i = 0; i < code.size();) {
        if (code.compare(i, 2, "//") == 0) {
            i = std::min(code.find('\n', i), code.size());
        } else if (code.compare(i, 2, "/*") == 0) {
            const size_t end = code.find("*/", i + 2);
            i                = end == std::string::npos ? code.size() : end + 2;
        } else if (code[i] == '"' || code[i] == '\'') {
            size_t end = i + 1;
            while (end < code.size() && code[end] != code[i]) end += code[end] == '\\' ? 2 : 1;
            end = std::min(end + 1, code.size());
            out += code.substr(i, end - i);
            i = end;
        } else {
            out += code[i++];
        }
    }
    return out;
}

// Without what the preprocessor leaves out for a condition that is written as 0, false, 1 or true, and without the lines of
// the conditions themselves. Not seen: a name that is never defined, as in `#ifdef NEVER`; raw strings; and a block that a
// condition of the language switches off, as in `if (false) {`.
std::string without_dead_code(const std::string &code)
{
    struct Chain
    {
        bool off;  // the branch here is left out
        bool sure; // one branch so far is taken in every case
    };
    const auto is_false = [](const std::string &c) { return c == "0" || c == "(0)" || c == "false" || c == "(false)" || c.rfind("0 &&", 0) == 0; };
    const auto is_true  = [](const std::string &c) { return c == "1" || c == "(1)" || c == "true" || c == "(true)"; };
    std::string        out;
    std::vector<Chain> open;
    for (size_t begin = 0; begin < code.size();) {
        const size_t      end  = std::min(code.find('\n', begin), code.size());
        const std::string line = code.substr(begin, end - begin);
        begin                  = end + 1;
        std::string  word, condition;
        const size_t hash = line.find_first_not_of(" \t");
        if (hash != std::string::npos && line[hash] == '#') {
            size_t at = std::min(line.find_first_not_of(" \t", hash + 1), line.size());
            while (at < line.size() && line[at] >= 'a' && line[at] <= 'z') word += line[at++];
            condition = line.substr(at);
            condition.erase(0, condition.find_first_not_of(" \t"));
            condition.erase(condition.find_last_not_of(" \t") + 1);
        }
        if (word == "if" || word == "ifdef" || word == "ifndef") {
            open.push_back({ word == "if" && is_false(condition), word == "if" && is_true(condition) });
        } else if (word == "elif" && !open.empty()) {
            open.back().off  = open.back().sure || is_false(condition);
            open.back().sure = open.back().sure || is_true(condition);
        } else if (word == "else" && !open.empty()) {
            open.back().off = open.back().sure;
        } else if (word == "endif" && !open.empty()) {
            open.pop_back();
        } else if (std::none_of(open.begin(), open.end(), [](const Chain &c) { return c.off; })) {
            out += line + "\n";
        }
    }
    return out;
}

// Each line without the blanks around it.
std::string trimmed_lines(const std::string &code)
{
    std::string out = "\n";
    for (size_t begin = 0; begin < code.size();) {
        const size_t end  = std::min(code.find('\n', begin), code.size());
        std::string  line = code.substr(begin, end - begin);
        line.erase(line.find_last_not_of(" \t") + 1);
        line.erase(0, line.find_first_not_of(" \t"));
        out += line + "\n";
        begin = end + 1;
    }
    return out;
}

// Where these whole lines are in trimmed_lines(). A hook that is switched off by something around it, like
// `if (false && ...)`, is another line. A condition on the line before would switch it off too: that line has to end a
// statement or a block, or open one.
size_t lines_with(const std::string &code, const std::string &statement)
{
    for (size_t at = code.find("\n" + statement + "\n"); at != std::string::npos; at = code.find("\n" + statement + "\n", at + 1)) {
        const size_t last = code.find_last_not_of('\n', at);
        if (last == std::string::npos || std::string(";{}:").find(code[last]) != std::string::npos)
            return at;
        const size_t begin = code.rfind('\n', last) + 1;
        if (code[begin] == '#')
            return at;
    }
    return std::string::npos;
}

// A lock: `statement`, whole, has its lines for itself before anything in `later`.
void check_lock(const std::string &file, const std::string &head, const std::string &statement, const std::string &later, size_t count = 1)
{
    INFO(file << ": " << head);
    const auto found = bodies(read(file), head);
    REQUIRE(found.size() == count);
    for (const std::string &body : found) {
        const std::string code = trimmed_lines(without_dead_code(without_comments(body)));
        const size_t      at = lines_with(code, statement), action = code.find(later);
        REQUIRE(at != std::string::npos);
        REQUIRE(action != std::string::npos); // else upstream changed the function: look at it again
        CHECK(at < action);
    }
}

// `hook` comes first, before anything in `later`.
void check_hook(const std::string &file, const std::string &head, const std::string &hook, const std::string &later, size_t count = 1)
{
    INFO(file << ": " << head);
    const auto found = bodies(read(file), head);
    REQUIRE(found.size() == count);
    for (const std::string &body : found) {
        const std::string code = without_dead_code(without_comments(body));
        const size_t      at = code.find(hook), action = code.find(later);
        REQUIRE(at != std::string::npos);
        REQUIRE(action != std::string::npos); // else upstream changed the function: look at it again
        CHECK(at < action);
    }
}

} // namespace

TEST_CASE("A lock that is commented out or switched off is not found", "[handoff][hooks]")
{
    const std::string lock = "if (refuse(\"a // b\")) return;";
    CHECK(lines_with(trimmed_lines(without_comments("{\n    " + lock + " // fork code\n")), lock) == 2);
    CHECK(lines_with(trimmed_lines("{\n    if (!store())\n        return false;\n"), "if (!store())\nreturn false;") == 2);
    for (const std::string off : { "// " + lock, "/* " + lock + " */", "/*\n" + lock + "\n*/", std::string("if (false && refuse(\"a // b\")) return;"), "if (false) " + lock,
                                   std::string("refuse(\"a // b\");"), "if (false)\n        " + lock, "if (0) // off\n\n        " + lock,
                                   "#if 0\n    " + lock + "\n#endif", "#if 0\n#ifdef X\n#endif\n    " + lock + "\n#else\n#endif", "#if (0)\n    " + lock + "\n#endif",
                                   "#if 0 && defined(X)\n    " + lock + "\n#endif", "#ifdef X\n#elif 0\n    " + lock + "\n#endif",
                                   "#if 1\n    x();\n#else\n    " + lock + "\n#endif" }) {
        INFO(off);
        CHECK(lines_with(trimmed_lines(without_dead_code(without_comments("{\n    " + off + "\n"))), lock) == std::string::npos);
    }
    for (const std::string on : { "#if 0\n    x();\n#endif\n    " + lock, "#if 0\n    x();\n#else\n    " + lock + "\n#endif",
                                  "x();\n    " + lock, "#if 1\n    " + lock + "\n#else\n#endif", "#if 0 || defined(X)\n    " + lock + "\n#endif",
                                  "#if 0\n#elif defined(X)\n    " + lock + "\n#endif" }) {
        INFO(on);
        CHECK(lines_with(trimmed_lines(without_dead_code(without_comments("{\n    " + on + "\n"))), lock) != std::string::npos);
    }
}

TEST_CASE("Every action that would print or upload is rerouted", "[handoff][hooks]")
{
    const std::string plater = "GUI/Plater.cpp";
    check_lock(plater, "void Plater::priv::on_action_print_plate(SimpleEvent&)", "if (Onslicer::send_to(q, false)) return;", "m_select_machine_dlg");
    check_lock(plater, "void Plater::priv::on_action_print_all(SimpleEvent&)", "if (Onslicer::send_to(q, true)) return;", "m_select_machine_dlg");
    check_lock(plater, "void Plater::priv::on_action_send_to_printer(bool", "if (Onslicer::send_to(q, isall)) return;", "m_send_to_sdcard_dlg");
    check_lock(plater, "void Plater::priv::on_action_send_to_multi_machine(", "if (Onslicer::send_to(q, false)) return;", "m_send_multi_dlg");
    check_lock(plater, "void Plater::priv::on_action_print_plate_from_sdcard(", "if (Onslicer::explain_no_print(q)) return;", "m_select_machine_dlg");
    check_lock(plater, "bool Plater::show_print_queue_dialog(", "if (Onslicer::explain_no_print(this)) return false;", "m_select_machine_dlg");
    check_lock(plater, "void Plater::send_gcode_legacy(", "if (Onslicer::send_to(this, false)) return;", "PrintHostJob");
    check_lock("GUI/ExtrusionCalibration.cpp", "void ExtrusionCalibration::on_click_cali(", "if (Onslicer::explain_no_print(this)) return;", "command_start_extrusion_cali");
    check_lock("Utils/CalibUtils.cpp", "void CalibUtils::send_to_print(", "if (GUI::Onslicer::no_print(error_message)) return;", "print_job", 2);
    // Every calibration that is sliced: refused before it writes files of its own.
    for (const std::string later : { "export_gcode(temp_gcode_path", "store_bbs_3mf(" })
        check_lock("Utils/CalibUtils.cpp", "bool CalibUtils::process_and_store_3mf(", "if (GUI::Onslicer::no_print(error_message)) return false;", later);
    // These three pass the refusal on, so that the page shows the message.
    for (const std::string fn : { "calib_flowrate(", "calib_generic_PA(", "calib_generic_auto_pa_cali(" })
        check_lock("Utils/CalibUtils.cpp", "bool CalibUtils::" + fn, "if (!process_and_store_3mf(&model, full_config, params, error_message))\nreturn false;", "send_to_print(");
    check_lock("Utils/CalibUtils.cpp", "void CalibUtils::calib_PA(", "if (GUI::Onslicer::no_print(error_message)) return;", "command_start_pa_calibration");
    check_lock("Utils/CalibUtils.cpp", "void CalibUtils::calib_flowrate_X1C(", "if (GUI::Onslicer::no_print(error_message)) return;", "command_start_flow_ratio_calibration");
}

// The functions behind the hooks need the GUI, so this is read in the source: each asks first, and nothing else opens them.
TEST_CASE("Every lock asks the one function", "[handoff][hooks]")
{
    const std::string actions = read("GUI/onslicer/HandoffActions.cpp");
    for (const std::string head : { "bool send_to(", "bool explain_no_print(", "bool no_print(", "bool show_send_menu(" }) {
        INFO(head);
        const auto found = bodies(actions, head);
        REQUIRE(found.size() == 1);
        CHECK(found.front().find("\n{\n    if (prints_here()) return false;\n") == 0);
        // The only other way on to upstream's code: the question saved the third choice, and the one function says so.
        const std::string rest = found.front().substr(found.front().find("return false;") + 1);
        CHECK((rest.find("return false;") != std::string::npos) == (head == "bool send_to("));
    }
    const std::string send = bodies(actions, "bool send_to(").front(), ask = bodies(actions, "Target ask_target(").front();
    CHECK(send.find("    if (target != Target::Here || !prints_here()) return true;\n    if (bambu_printer()) return false;\n") != std::string::npos);
    CHECK(ask.find("return save_target(parent, Target::Here, update_send_label) ? Target::Here : Target::Ask;") != std::string::npos);

    fs::ifstream      in(fs::path(ONSLICER_SOURCE_DIR) / "onslicer/handoff/NoPrint.cpp", std::ios::binary);
    std::string       text((std::istreambuf_iterator<char>(in)), {});
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    CHECK(text.find("bool refuse_print(const char *entry)\n{\n    if (prints_here()) return false;\n") != std::string::npos);
    CHECK(text.find("? false : refuse_print(entry);") != std::string::npos);
    size_t decided = 0;
    for (size_t at = text.find("Target::Here"); at != std::string::npos; at = text.find("Target::Here", at + 1)) ++decided;
    CHECK(decided == 1);
}

TEST_CASE("The functions that print or upload refuse", "[handoff][hooks]")
{
    const std::string agent = "Utils/NetworkAgent.cpp";
    for (const std::string fn : { "start_print", "start_print_queue_task", "upload_print_queue_content", "start_local_print_with_record", "start_local_print", "start_sdcard_print" })
        check_lock(agent, "int NetworkAgent::" + fn + "(", "if (Onslicer::refuse_print(\"" + fn + "\")) return BAMBU_NETWORK_ERR_INVALID_HANDLE;", fn + "_ptr(");
    check_lock(agent, "int NetworkAgent::start_send_gcode_to_sdcard(", "if (Onslicer::refuse_upload(\"start_send_gcode_to_sdcard\", params.project_name, bool(update_fn))) return BAMBU_NETWORK_ERR_INVALID_HANDLE;", "start_send_gcode_to_sdcard_ptr(");
    check_lock("Utils/PrintHost.cpp", "void PrintHostJobQueue::enqueue(", "if (Onslicer::refuse_print(\"PrintHostJobQueue::enqueue\")) return;", "channel_jobs.push");
    check_lock("GUI/SendToPrinter.cpp", "void SendToPrinterDialog::on_ok(", "if (Slic3r::Onslicer::refuse_print(\"SendToPrinterDialog::on_ok\")) return;", "m_is_canceled = false");
    for (const std::string fn : { "command_start_extrusion_cali", "command_start_pa_calibration", "command_start_flow_ratio_calibration" })
        check_lock("GUI/DeviceManager.cpp", "int MachineObject::" + fn + "(", "if (Slic3r::Onslicer::refuse_print(\"" + fn + "\")) return -1;", "publish_json");

    // A new function of the plugin with one of these words in its name has to be looked at.
    const std::string text = read(agent);
    size_t            starts = 0;
    for (const std::string head : { "int NetworkAgent::start_", "int NetworkAgent::upload_" })
        starts += bodies(text, head).size();
    CHECK(starts == 9); // the seven above, start_subscribe, and start_publish (to the model site)
}

TEST_CASE("Nothing in the way of reading from the printer is hooked", "[handoff][hooks]")
{
    const std::vector<std::pair<std::string, std::string>> untouched = {
        { "GUI/Plater.cpp", "void Sidebar::sync_ams_list(" },
        { "GUI/Plater.cpp", "std::map<int, DynamicPrintConfig> Sidebar::build_filament_ams_list(" },
        { "GUI/DeviceManager.cpp", "int MachineObject::command_request_push_all(" },
        { "GUI/DeviceManager.cpp", "int MachineObject::publish_json(" },
        { "GUI/DeviceManager.cpp", "int MachineObject::parse_json(" },
        { "GUI/DeviceManager.cpp", "int MachineObject::cloud_publish_json(" },
        { "GUI/DeviceManager.cpp", "int MachineObject::local_publish_json(" },
        { "Utils/NetworkAgent.cpp", "int NetworkAgent::send_message(" },
        { "Utils/NetworkAgent.cpp", "int NetworkAgent::send_message_to_printer(" },
        { "Utils/NetworkAgent.cpp", "int NetworkAgent::connect_printer(" },
        { "Utils/NetworkAgent.cpp", "bool NetworkAgent::start_discovery(" },
        { "Utils/NetworkAgent.cpp", "int NetworkAgent::set_user_selected_machine(" },
    };
    for (const auto &[file, head] : untouched) {
        INFO(file << ": " << head);
        const auto found = bodies(read(file), head);
        CHECK_FALSE(found.empty());
        for (const std::string &body : found)
            CHECK(body.find("Onslicer::") == std::string::npos);
    }
}

TEST_CASE("A file opened for viewing that cannot be sent to a print host is told so", "[handoff][hooks]")
{
    check_lock("GUI/Plater.cpp", "void Plater::send_gcode_legacy(", "if (p->model.objects.empty()) Onslicer::explain_viewed_file(this);",
               "p->model.objects.empty())\nreturn;");
    // Only for a file that was opened for viewing, and the words the user reads.
    check_lock("GUI/onslicer/HandoffActions.cpp", "void explain_viewed_file(",
               "if (plater->only_gcode_mode() || plater->using_exported_file())\n"
               "tell_later(plater, _L(\"Nothing was sent. A file that was opened only for viewing cannot be sent to this printer from this app. "
               "Open the project and slice it first.\"));",
               "});");
}

TEST_CASE("The log files are plain text", "[log][hooks]")
{
    const std::string app = "GUI/GUI_App.cpp", head = "static LogEncOptions s_get_log_enc_opts()";
    check_lock(app, head, "enc_options.enc_type = LogEncOptions::LOG_ENC_NONE;", "if (enc_options.enc_type == ");
    // Nothing gives it another value, in neither kind of build.
    const std::string code  = without_dead_code(without_comments(bodies(read(app), head).front()));
    const auto        count = [&code](const std::string &what) {
        size_t n = 0;
        for (size_t at = code.find(what); at != std::string::npos; at = code.find(what, at + 1)) ++n;
        return n;
    };
    CHECK(count("enc_type = ") == 2);
    CHECK(count("enc_type = LogEncOptions::LOG_ENC_NONE;") == 2);
}

// As the README says. If the fork is to stop it one day, this is the test to change.
TEST_CASE("The Helio upload is as upstream has it", "[handoff][hooks]")
{
    const std::vector<std::pair<std::string, std::string>> path = {
        { "GUI/Plater.cpp", "void Plater::priv::on_helio_input_dlg(" },
        { "GUI/Plater.cpp", "void Plater::priv::on_helio_process(" },
        { "Utils/HelioDragon.cpp", "bool HelioBackgroundProcess::helio_thread_start(" },
        { "Utils/HelioDragon.cpp", "HelioQuery::UploadFileResult HelioQuery::upload_file_to_presigned_url(" },
    };
    for (const auto &[file, head] : path) {
        INFO(file << ": " << head);
        const auto found = bodies(read(file), head);
        REQUIRE(found.size() == 1); // else upstream changed it: look at it again
        CHECK(found.front().find("Onslicer::") == std::string::npos);
    }
}

TEST_CASE("Upstream's version check is off, and the update starts at the end of the exit", "[update][hooks]")
{
    const std::string app = "GUI/GUI_App.cpp";
    check_hook(app, "void GUI_App::check_new_version(", "return Onslicer::check_for_update(by_user != 0);", "Http::get");
    check_hook(app, "int GUI_App::OnExit()", "Onslicer::finish_update();", "return wxApp::OnExit();");
    check_hook("GUI/VersionPolicyDialog.cpp", "void VersionPolicyDialog::UpdateByPolicyHits(", "build_html(result.all_hits)", "Onslicer::policy_note()");
    check_hook("GUI/MsgDialog.cpp", "wxBoxSizer *Newer3mfVersionDialog::get_msg_sizer()", "download_url = Onslicer::release_page();", "download_link = new");
    check_hook("GUI/MsgDialog.cpp", "wxBoxSizer *Newer3mfVersionDialog::get_btn_sizer()", "return (void) wxLaunchDefaultBrowser(Onslicer::release_page());", "\"cloud_software_url\"");
    // The other ways to upstream's windows for a new version are only called from functions that nothing calls now.
    const std::string text  = read(app);
    auto              count = [&](const std::string &call) {
        size_t n = 0;
        for (size_t at = text.find(call); at != std::string::npos; at = text.find(call, at + 1)) ++n;
        return n;
    };
    CHECK(count("->check_update(") == 1);
    CHECK(count("request_new_version(") == 3); // the definition, check_update, check_beta_version
    CHECK(count("enter_force_upgrade()") == 2); // the definition, check_update
}
