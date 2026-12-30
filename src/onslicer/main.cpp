#include "Create.hpp"
#include "Files.hpp"
#include "Inspect.hpp"
#include "OpenProjects.hpp"
#include "Strip.hpp"
#include "Update.hpp"

#include "libslic3r/Log.hpp"

#include <boost/nowide/args.hpp>
#include <boost/nowide/filesystem.hpp>
#include <boost/nowide/iostream.hpp>
#include <chrono>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#endif

using namespace Onslicer;

static const char *const Usage = R"(Works on closed Bambu Studio projects without the app. Prints one JSON object.

onslicer-cli inspect <project.3mf> [--source <mesh.stl>]...
onslicer-cli create <new.3mf> --template <project.3mf> --mesh <mesh.stl>[*copies]... [common options]
onslicer-cli update <project.3mf> --mesh <mesh.stl>... [--part <part>=<mesh.stl>]... [--add <mesh.stl>[*copies]]... [common options]
onslicer-cli strip <project.3mf> [--output <new.3mf>] [--backup-dir <folder>] [--dry-run]

strip removes what Onslicer wrote into a project: the links to Onshape, the mesh files and the record of the cuts. Do that
before you share a project with only a piece of a part in it, because the whole part is in there, too. The backup beside the
project still has it.

update:
  --mesh <file>              new mesh for the parts with the name of this file
  --part <part>=<file>       new mesh for a part: its name, guid:<guid> or part:<object id>/<index>;
                             cut:<name> = all pieces that were cut from the file recorded under this name
  --add <file>[*copies]      a new object on free space, or on a new plate
  --old-mesh <file>          what a part was made from before, same name as the part; more reliable than a guess
  --old-part <part>=<file>   the same for a part, named as in --part
  --output <file>            write a new project and leave this one alone
  --backup-dir <folder>      default: .onslicer/backups beside the project
  --when-moved stay|follow   the answer when a part was moved as a whole inside its file; without it: exit code 4

  --when-unsure apply|skip   the answer when a part changed so much that its cut may be in the wrong place
  --same-part <link>=yes:<id>, or no
                             whether a new body is a part of a split that is gone, after a large change; id: replaced_id in the question
  --same-name <link>=yes:<id>
                             a part that only has the name of a linked one is that part, for each such part in the question
  --reading <link>=<n>       which of the listed readings of an old cut is right; without a link: <mesh file>=<n>

create and update:
  --one-object <name>        all files of --add, or of --mesh in create, become parts of one object with this name
  --dry-run                  print the plan, write nothing
  --set <name>=<value>       one policy value, for example --set paint=keep or --set levels.overlap=refuse
  --policy <file.json>       policy values from a file; the names are in the output of a dry run
  --link-data <file.json>    goes to Auxiliaries/Onshape/link.json
  --metadata <name>=<value>  of the model
  --auxiliary <path>=<file>  goes to Auxiliaries/<path>

other programs: onslicer/CLI.md in the source code is the contract. --version prints its number and what this program can
do, --supports <feature> asks for one thing (exit code 0: yes). Parts are named with --part guid:<guid>, because
--mesh cannot tell two files with the same name apart.

all:
  --json                     accepted, this is the only format
  --parent-pid <pid>         end when the program with this process id, which has started this one, is gone (not on Windows)
  --temp-dir <folder>        where running apps keep their open projects; default: found automatically

Exit code: 0 done, planned or nothing to do; 6 the same with warnings, see "findings";
nothing was written: 1 error; 2 wrong usage; 3 refused, see "findings"; 4 needs a decision, see "decision";
5 Bambu Studio has the project open.
)";

namespace {

// See onslicer/CLI.md. A new feature gets a new number, unless no version with the present one was given to anybody.
constexpr int     Contract   = 7;
const char *const Features[] = { "add", "new-bodies", "old-splits", "one-object", "parent-pid", "reading", "same-name", "same-part", "split", "strip", "when-unsure" };

struct UsageError : Error
{
    using Error::Error;
    const char *code() const override { return "usage"; }
};

std::pair<std::string, std::string> split(const std::string &option, const std::string &value, bool last = false)
{
    const size_t at = last ? value.rfind('=') : value.find('=');
    if (at == std::string::npos || at == 0)
        throw UsageError(option + " needs <name>=<value>");
    return { value.substr(0, at), value.substr(at + 1) };
}

// <part>=<mesh file>, and both can have a "=" in them. The first one ends a guid or a number. After a name, the file says it.
Replacement named_part(const std::string &option, const std::string &value)
{
    const bool  exact = value.rfind("guid:", 0) == 0 || value.rfind("part:", 0) == 0;
    auto        out   = split(option, value, !exact);
    for (size_t at = value.find('=', 1); !exact && at != std::string::npos && !boost::filesystem::exists(out.second); at = value.find('=', at + 1))
        if (boost::filesystem::exists(value.substr(at + 1)))
            out = { value.substr(0, at), value.substr(at + 1) };
    if (out.first == "guid:" || out.first == "part:" || out.first == "cut:")
        throw UsageError(option + " has nothing after " + out.first + (out.first == "guid:" ? ", use part:<object id>/<position> for a part without a guid" : ""));
    return { out.second, out.first };
}

// A program that ends or crashes does not end those that it has started. Windows has jobs for that. This can be at any
// moment: a project is replaced in one step, or not at all.
void end_with(const std::string &parent)
{
    if (parent.empty() || parent.size() > 9 || parent.find_first_not_of("0123456789") != std::string::npos)
        throw UsageError("--parent-pid needs a process id");
#ifndef _WIN32
    const pid_t pid = pid_t(std::atol(parent.c_str()));
    std::thread([pid] {
        while (::getppid() == pid)
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::_Exit(1);
    }).detach();
#endif
}

// <file>*<copies>
NewPart with_copies(const std::string &value)
{
    NewPart out{ value, 1 };
    if (const size_t star = value.rfind('*'); star != std::string::npos) {
        out.copies = std::atoi(value.substr(star + 1).c_str());
        out.mesh_file.resize(star);
        if (out.copies < 1)
            throw UsageError("the number of copies must be at least 1");
    }
    return out;
}

// The number comes first, so that a caller sees at once what it talks to.
void print(const Json &result)
{
    Json out{ { "contract", Contract } };
    for (const auto &[name, value] : result.items())
        out[name] = value;
    boost::nowide::cout << dump(out) << std::endl;
}

int run(int argc, char **argv)
{
    if (argc == 2 && std::string(argv[1]) == "--version") {
        print({ { "features", Features } });
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--supports") {
        if (argc != 3)
            throw UsageError("--supports needs one feature");
        const bool yes = std::find(std::begin(Features), std::end(Features), std::string(argv[2])) != std::end(Features);
        print({ { "feature", argv[2] }, { "supported", yes } });
        return yes ? 0 : 1;
    }
    if (argc < 2)
        throw UsageError("a command is missing: inspect, create, update or strip");
    if (std::string(argv[1]) == "--help" || std::string(argv[1]) == "help") {
        boost::nowide::cout << Usage;
        return 0;
    }
    const std::string command = argv[1];
    if (command != "inspect" && command != "create" && command != "update" && command != "strip")
        throw UsageError("there is no command " + command);

    std::string              project, template_project;
    std::vector<std::string> temp_folders;
    InspectOptions           inspect_options;
    CreateOptions            create_options;
    UpdateOptions            update_options;
    Extras                   extras;
    Policy                   policy;
    std::vector<std::pair<std::string, std::string>> policy_values; // stronger than the file, wherever they are
    std::vector<NewPart>     additions;
    std::string              one_object;
    bool                     dry_run = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto        only = [&](std::initializer_list<const char *> commands) {
            if (std::none_of(commands.begin(), commands.end(), [&command](const char *c) { return command == c; }))
                throw UsageError(command + " has no option " + arg);
        };
        const auto value = [&] {
            if (i + 1 >= argc)
                throw UsageError(arg + " needs a value");
            return std::string(argv[++i]);
        };
        if (arg.rfind("--", 0) != 0) {
            if (!project.empty())
                throw UsageError("one project at a time");
            project = arg;
        } else if (arg == "--json") {
        } else if (arg == "--parent-pid")
            end_with(value());
        else if (arg == "--temp-dir")
            temp_folders.push_back(value());
        else if (arg == "--source") {
            only({ "inspect" });
            inspect_options.sources.push_back(value());
        } else if (arg == "--mesh") {
            only({ "create", "update" });
            const std::string file = value();
            if (command == "create")
                additions.push_back(with_copies(file));
            else
                update_options.replacements.push_back({ file, {} });
        } else if (arg == "--add") {
            only({ "update" });
            additions.push_back(with_copies(value()));
        } else if (arg == "--one-object") {
            only({ "create", "update" });
            one_object = value();
            if (one_object.empty())
                throw UsageError("--one-object needs a name");
        } else if (arg == "--template") {
            only({ "create" });
            create_options.template_project = value();
        } else if (arg == "--part") {
            only({ "update" });
            update_options.replacements.push_back(named_part(arg, value()));
        } else if (arg == "--old-mesh") {
            only({ "update" });
            update_options.old_meshes.push_back({ value(), {} });
        } else if (arg == "--old-part") {
            only({ "update" });
            update_options.old_meshes.push_back(named_part(arg, value()));
        } else if (arg == "--output") {
            only({ "update", "strip" });
            update_options.output = value();
        } else if (arg == "--backup-dir") {
            only({ "update", "strip" });
            update_options.backup_folder = value();
        } else if (arg == "--when-moved") {
            only({ "update" });
            const std::string answer = value();
            if (answer != "stay" && answer != "follow")
                throw UsageError("--when-moved needs stay or follow");
            policy_values.emplace_back("moved", answer);
        } else if (arg == "--when-unsure") {
            only({ "update" });
            const std::string answer = value();
            if (answer != "apply" && answer != "skip")
                throw UsageError("--when-unsure needs apply or skip");
            policy_values.emplace_back("unsure", answer);
        } else if (arg == "--same-part") {
            only({ "update" });
            const auto [part, answer] = split(arg, value(), true);
            const bool yes = answer.size() == 20 && answer.compare(0, 4, "yes:") == 0 && answer.find_first_not_of("0123456789abcdef", 4) == std::string::npos;
            if (answer != "no" && !yes)
                throw UsageError("--same-part needs <link>=no or <link>=yes:<id>, with replaced_id from the question");
            update_options.same_parts.emplace_back(part, yes ? answer.substr(4) : answer);
        } else if (arg == "--same-name") {
            only({ "update" });
            const auto [link, answer] = split(arg, value(), true);
            const std::string id      = answer.rfind("yes:", 0) == 0 ? answer.substr(4) : "";
            if (id.size() != 16 || id.find_first_not_of("0123456789abcdef") != std::string::npos)
                throw UsageError("--same-name needs <link>=yes:<id>, with the id of the part from the question; there is no other answer, and --when-unsure leaves such parts alone");
            update_options.same_names.push_back({ link, id });
        } else if (arg == "--reading") {
            only({ "update" });
            const auto [part, number] = split(arg, value(), true);
            if (number.empty() || number.size() > 6 || number.find_first_not_of("0123456789") != std::string::npos || std::atoi(number.c_str()) < 1)
                throw UsageError("--reading needs <link>=<number>");
            update_options.readings.emplace_back(part, std::atoi(number.c_str()));
        } else if (arg == "--rewrite-unchanged") { // for tests, not in the help
            only({ "update" });
            update_options.rewrite_unchanged = true;
        } else if (arg == "--dry-run") {
            only({ "create", "update", "strip" });
            dry_run = true;
        } else {
            only({ "create", "update" });
            if (arg == "--set")
                policy_values.push_back(split(arg, value()));
            else if (arg == "--policy") {
                const Json values = parse_json(read_file(value()));
                if (values.is_discarded())
                    throw Error("the policy file is not JSON");
                policy.apply(values);
            } else if (arg == "--link-data")
                extras.link_data = read_file(value());
            else if (arg == "--metadata")
                extras.metadata.insert(split(arg, value()));
            else if (arg == "--auxiliary") {
                const auto [name, file]  = split(arg, value());
                extras.auxiliaries[name] = read_file(file);
            } else
                throw UsageError("there is no option " + arg);
        }
    }
    if (project.empty())
        throw UsageError(command + " needs a project file");
    if (!one_object.empty() && additions.empty())
        throw UsageError(command == "create" ? "--one-object needs --mesh" : "--one-object needs --add");
    if (!one_object.empty() && std::any_of(additions.begin(), additions.end(), [](const NewPart &part) { return part.copies != 1; }))
        throw UsageError("--one-object does not go with copies");
    for (const auto &[name, value] : policy_values)
        policy.apply(name, value);
    if (temp_folders.empty())
        temp_folders = bambu_temp_folders();

    Json out;
    if (command == "inspect") {
        inspect_options.temp_folders = temp_folders;
        out                          = inspect(project, inspect_options);
    } else if (command == "strip")
        out = strip(project, { update_options.output, update_options.backup_folder, dry_run, temp_folders, {} });
    else if (command == "create") {
        if (create_options.template_project.empty())
            throw UsageError("create needs --template");
        create_options.parts      = additions;
        create_options.one_object = one_object;
        create_options.extras  = extras;
        create_options.policy  = policy;
        create_options.dry_run = dry_run;
        out                    = create(project, create_options);
    } else {
        if (update_options.replacements.empty() && additions.empty() && extras.empty())
            throw UsageError("update needs --part, --mesh or --add");
        update_options.additions    = additions;
        update_options.one_object   = one_object;
        update_options.extras       = extras;
        update_options.policy       = policy;
        update_options.dry_run      = dry_run;
        update_options.temp_folders = temp_folders;
        out                         = update(project, update_options);
    }
    print(out);
    const std::string status = out.value("status", "");
    return status == "project-open" ? 5 : status == "refused" ? 3 : status == "needs-decision" ? 4 : out.value("level", "") == "warn" ? 6 : 0;
}

} // namespace

int main(int argc, char **argv)
{
    boost::nowide::args utf8(argc, argv);
    boost::nowide::nowide_filesystem(); // paths are UTF-8 on Windows too
    Slic3r::set_logging_level(0);
    try {
        return run(argc, argv);
    } catch (const UsageError &e) {
        boost::nowide::cerr << e.what() << "\nonslicer-cli --help prints the options\n";
        print({ { "status", "error" }, { "code", e.code() }, { "error", e.what() } });
        return 2;
    } catch (const NoPartError &e) {
        print({ { "status", "error" }, { "code", e.code() }, { "error", e.what() }, { "findings", e.findings } });
        return 1;
    } catch (const Error &e) {
        print({ { "status", "error" }, { "code", e.code() }, { "error", e.what() } });
        return std::string(e.code()) == "project-open" ? 5 : 1;
    } catch (const std::exception &e) {
        print({ { "status", "error" }, { "code", "error" }, { "error", e.what() } });
        return 1;
    }
}
