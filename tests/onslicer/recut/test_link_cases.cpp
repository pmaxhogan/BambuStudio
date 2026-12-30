// plan_links() against the rows of link_cases.hpp, and what it says about each part against what an update does.
#include "link_cases.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/regex.hpp>
#include <boost/algorithm/string/replace.hpp>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::LinkStatus;
using CR::Verdict;

namespace {
std::string text_of(const CR::LinkPart &part)
{
    static const char *const names[] = { "written", "up to date", "asked", "waits", "left", "refused", "none" };
    return names[int(part.verdict)] + (part.code.empty() ? "" : " " + part.code);
}
// "1: written, X: left same-name"
std::string said(const CaseProject &p, const std::vector<CR::LinkPart> &parts)
{
    std::map<char, std::set<std::string>> of;
    for (const CR::LinkPart &part : parts)
        of[p.who.at(p.model.objects[part.at.object]->volumes[part.at.volume]->part_guid())].insert(text_of(part));
    std::set<std::string> lines;
    for (const auto &[letter, texts] : of)
        lines.insert(std::string(1, letter) + ": " + boost::algorithm::join(texts, " / "));
    return boost::algorithm::join(lines, ", ");
}
std::string sorted(const std::string &text)
{
    std::vector<std::string> parts;
    boost::algorithm::split_regex(parts, text, boost::regex(", "));
    return boost::algorithm::join(std::set<std::string>(parts.begin(), parts.end()), ", ");
}
} // namespace

TEST_CASE("An update does with each part of a project what the rules say", "[recut][links][cases]")
{
    const std::vector<LinkCase> &all = link_cases();
    REQUIRE(all.size() > 40);
    for (const LinkCase &one : all) {
        INFO(one.name);
        CaseProject p;
        one.make(p);
        std::string          links = p.links();
        const CR::MeshReader read  = [](const std::string &) { return std::optional<indexed_triangle_set>(CaseProject::new_mesh()); };
        const auto           plan  = [&](const std::string &file) { return CR::plan_links(p.model, p.recipe, links, { { "l_a", file, "" } }, {}, read, p.aux); };
        const std::string    file  = (p.dir / "new" / "a.stl").string();
        auto                 plans = plan(file);
        REQUIRE(plans.size() == 1);
        INFO("status " << int(plans[0].result.status) << " " << plans[0].result.code << " " << plans[0].result.message);
        const auto parts = CR::all_parts(p.model, plans[0]);
        CHECK(said(p, parts) == sorted(one.want));
        size_t solid = 0;
        for (const ModelObject *o : p.model.objects)
            solid += std::count_if(o->volumes.begin(), o->volumes.end(), [](const ModelVolume *v) { return v->is_model_part(); });
        CHECK(parts.size() == solid);
        for (const CR::LinkPart &part : parts)
            CHECK(part.link == "l_a");

        // Without a new mesh the same is said, only that nothing is written.
        std::string waits = sorted(one.want);
        boost::algorithm::replace_all(waits, "written", "waits");
        boost::algorithm::replace_all(waits, "up to date", "waits");
        boost::algorithm::replace_all(waits, "asked cut-record-other-file", "waits cut-record-other-file");
        const auto without = plan("");
        CHECK(said(p, CR::all_parts(p.model, without[0])) == waits);
        CHECK(without[0].result.status != LinkStatus::Updated);

        // What is changed is what is called written.
        std::map<const ModelVolume *, double> was;
        for (const ModelObject *o : p.model.objects)
            for (const ModelVolume *v : o->volumes)
                was[v] = CR::mesh_volume(v->mesh().its);
        boost::filesystem::create_directories(p.dir / "new");
        REQUIRE(CR::write_solid(file, CaseProject::new_mesh()));
        std::vector<const ModelVolume *> volumes;
        for (const CR::LinkPart &part : parts)
            volumes.push_back(p.model.objects[part.at.object]->volumes[part.at.volume]);
        std::set<ObjectID> changed;
        CR::apply_links(p.model, p.recipe, links, std::move(plans), changed, p.aux);
        for (size_t i = 0; i < parts.size(); ++i)
            CHECK((std::abs(CR::mesh_volume(volumes[i]->mesh().its) - was.at(volumes[i])) > 0.5) == (parts[i].verdict == Verdict::Written));
    }
}
