// What a finding means, in words.
#include "RecutDetail.hpp"

#include <cstdarg>
#include <cstdio>

namespace Slic3r { namespace Recut {

static std::string text(const char *format, ...)
{
    char    buffer[400];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return buffer;
}

// "Y: 70.0 mm before, 100.0 mm now", for each axis of the CAD file that changed.
static std::string size_change(const Finding &finding, const RefreshPlan &plan)
{
    std::string out;
    for (const SolidPlan &s : plan.solids)
        if (s.solid == finding.solid && !s.size_old.isZero())
            for (int i = 0; i < 3; ++i)
                if (std::abs(s.size_new[i] - s.size_old[i]) >= 0.05)
                    out += text("%s%c: %.1f mm before, %.1f mm now", out.empty() ? " Size along " : "; ", "XYZ"[i], s.size_old[i], s.size_new[i]);
    if (!out.empty())
        return out + ".";
    for (const SolidPlan &s : plan.solids)
        if (s.solid == finding.solid && !s.size_old.isZero())
            return " Its outer size is the same.";
    return "";
}

static std::string new_bodies(const Finding &finding, const RefreshPlan &plan, bool added)
{
    std::string out;
    for (const NewBody &b : plan.new_bodies)
        if (b.op == finding.op && b.next_to.empty() != added) {
            const Vec3d size = used_bounding_box(b.mesh).size();
            out += (out.empty() ? "" : ", ") + (added ? b.name + " " : std::string()) + text("(%.1f x %.1f x %.1f mm)", size.x(), size.y(), size.z());
        }
    return out;
}

static std::string replaced_body(const Finding &finding, const RefreshPlan &plan)
{
    for (const ReplacedBody &r : plan.replaced)
        if (r.op == finding.op && r.output == finding.output)
            return text("%.1f x %.1f x %.1f mm before", r.size_old.x(), r.size_old.y(), r.size_old.z()) + text(", %.1f x %.1f x %.1f mm now", r.size_new.x(), r.size_new.y(), r.size_new.z()) +
                   (r.likely ? "" : ", at another place");
    return "";
}

// Without this a small negative number becomes "-0.00". `step` is the last digit that is printed.
static double no_negative_zero(double value, double step) { return std::abs(value) < 0.5 * step ? 0. : value; }

std::string describe(const Reading &reading)
{
    std::string out;
    for (const HalfSpace &h : reading.planes) {
        int axis = 0;
        h.n.cwiseAbs().maxCoeff(&axis);
        const Vec3d  n = (h.n[axis] < 0. ? -1. : 1.) * h.n;
        const double d = no_negative_zero((h.n[axis] < 0. ? -1. : 1.) * h.d, 0.01);
        out += out.empty() ? "" : " and ";
        if (std::abs(h.n[axis]) > 0.99999)
            out += text("%c = %.2f mm", "xyz"[axis], d);
        else
            out += text("%.2f mm along (%.3f, %.3f, %.3f)", d, no_negative_zero(n.x(), 0.001), no_negative_zero(n.y(), 0.001), no_negative_zero(n.z(), 0.001));
    }
    out = "cut at " + out;
    if (reading.turn > 0.05)
        out += text(", part turned by %.0f degrees", reading.turn);
    return out;
}

static std::string readings_of(const Finding &f, const RefreshPlan &plan)
{
    constexpr int Most = 4;
    std::string   out;
    int           n = 0;
    // Those of this piece. The first of them is the one that is used.
    std::vector<std::pair<size_t, const Reading *>> own;
    for (const PlanReading &r : plan.readings)
        for (const auto &[op, index] : r.places)
            if (op == f.op && (own.empty() || std::none_of(own.begin(), own.end(), [&r](const auto &o) { return o.second == &r.reading; })))
                own.emplace_back(index, &r.reading);
    std::stable_sort(own.begin(), own.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &[index, reading] : own)
        if (++n <= Most)
            out += (n > 1 ? "; or: " : f.level < Level::Ask ? " Most likely: " : " It could be: ") + describe(*reading);
    if (n > Most)
        out += text("; and %d more", n - Most);
    return out.empty() ? out : out + ".";
}

TooMuchWork::TooMuchWork() : std::runtime_error(describe(Finding { Reason::TooLarge }, {})) {}

// A copy of the part that stays, see RefreshPlan::staying.
static std::string copy_stays(Reason reason)
{
    const char *why = reason == Reason::ContourCut         ? "it was cut by its contours, and such a cut cannot be repeated" :
                      reason == Reason::SelfCheckFailed    ? "its cut could not be reproduced when it was made, so it cannot be repeated" :
                      reason == Reason::AnchorNotSupported ? "its cut plane is set to move with the size of the part, which is not supported yet" :
                                                             "its cut cannot be repeated";
    return std::string("This copy stays as it is: ") + why + ". To update it, delete its pieces, add the part again, and cut it again.";
}

std::string describe(const Finding &f, const RefreshPlan &plan)
{
    if (is_staying_copy(f))
        return copy_stays(f.reason);
    const double percent = 100. * f.value;
    std::string  connector = "Connector " + std::to_string(f.connector + 1);
    for (const ConnectorPlan &c : plan.connectors)
        if (c.op == f.op && c.connector == f.connector && !c.name.empty())
            connector = c.name;
    switch (f.reason) {
    case Reason::SourceNotFound: return "The object does not come from the given file.";
    case Reason::PlaneNotRigid: return "The cut plane is scaled or skewed.";
    case Reason::NothingToRefresh: return "No piece in this project comes from the given file.";
    case Reason::Unchanged: return "The file gives the same part as before.";
    case Reason::PlanOutdated: return "The project changed in the meantime.";
    case Reason::PlanRefused: return "The refresh was refused.";
    case Reason::Canceled: return "Canceled. Nothing was changed.";
    case Reason::RecordNotStored: return "The record of cuts and splits could not be stored in the project. You can try again.";
    case Reason::RecordFull: return "The record of cuts and splits in this project is full.";
    case Reason::ContourCut: return "This was cut by its contours, with parts moved to the other side. Such a cut cannot be repeated.";
    case Reason::SelfCheckFailed: return "The cut could not be reproduced when it was made, so it cannot be repeated.";
    case Reason::AnchorNotSupported: return "The cut plane is set to move with the size of the part. That is not supported yet.";
    case Reason::AnchorUndecided: return "The cut plane stays where it was in the CAD file. Please check that this is what you want.";
    case Reason::InferredSplit: return "The split was not recorded. The part was found among the bodies of the old file.";
    case Reason::InferredCut: return "The cut was not recorded. Its plane was read off the pieces.";
    case Reason::InferredAmbiguous: return "The piece fits the part in several ways, so its cut could be put in the wrong place." + readings_of(f, plan);
    case Reason::ReadingChosen: return "The piece fits the part in several ways, and one of them was chosen.";
    case Reason::StockCutBroken: return "The original cut left a damaged mesh. The refresh repairs it.";
    case Reason::AnotherPart: return text("Only %.0f%% of the surface is near where it was. This may be another part, or it changed a lot.", percent) + size_change(f, plan);
    case Reason::LargeChange: return text("The part changed a lot: only %.0f%% of its surface is near where it was. The cut may no longer suit it.", percent) + size_change(f, plan);
    case Reason::SurfaceChanged: return text("%.0f%% of the old surface changed.", percent) + size_change(f, plan);
    case Reason::PartGrew: return text("The change was taken as the part growing by %.2f mm, not as a move. The cut stayed in place.", f.value);
    case Reason::PartMoved: return text("The part seems to have moved by %.2f mm in its CAD file.", f.value);
    case Reason::NewBodies: return text("New separate bodies in the file: %.0f.", f.value);
    case Reason::BodyMissing: return text("Bodies that are no longer in the file: %.0f.", f.value);
    case Reason::BodyNotFound: return "It cannot be told which body of the new file this part is.";
    case Reason::SourceNotClosed: return text("The new part is not closed. Open edges: %.0f.", f.value);
    case Reason::TooLarge: return "Repeating the cuts and splits of this part would take too much work. A file with fewer triangles may help.";
    case Reason::OldSourceMissing: return "The project lost its copy of the old part, so the change could only be judged by the pieces.";
    case Reason::PieceEdited: return "The piece was changed after the cut. A refresh would lose that change.";
    case Reason::OlderPlace: {
        if (f.unplaced)
            return "The project does not know which version its place is from.";
        const std::string arranged = "The parts of its object are arranged as in an older version of the file.";
        // Somebody has said that it goes to its new place.
        const auto        at       = [](const Vec3d &p) { return text("%.2f, %.2f, %.2f mm", no_negative_zero(p.x(), 0.01), no_negative_zero(p.y(), 0.01), no_negative_zero(p.z(), 0.01)); };
        return f.level >= Level::Ask ? arranged : arranged + " Its place in the file was " + at(f.from) + " then and is " + at(f.to) + " in the newest version loaded into this project.";
    }
    case Reason::PartIdsLost: return "The parts of this project had no ids any more (saved by an older program?). They were matched by their shape: look at the result.";
    case Reason::FoundByShape: return "It has the shape of this piece, but the project does not know it as one.";
    case Reason::PieceAmbiguous: return "Several recorded pieces look like this one.";
    case Reason::PieceMissing: return "It was deleted, or it was changed and then cut again. Nothing is updated for it.";
    case Reason::PaintTooDeep: return "The paint is too detailed to be kept on a new mesh. Remove it, then update again.";
    case Reason::PieceEmpty: return "Nothing of the new part is left on this side of the cut.";
    case Reason::PieceNotClosed: return text("The new piece is not closed. Open edges: %.0f.", f.value);
    case Reason::SectionOutline: return text("The cut face has another number of outlines or holes: %.0f before, %.0f now.", f.limit, f.value);
    case Reason::SectionChanged: return text("The old and new cut face overlap by only %.0f%%.", percent);
    case Reason::ShellCount: return text("The piece has another number of separate bodies: %.0f before, %.0f now.", f.limit, f.value);
    case Reason::VolumeChanged: return text("The volume of the piece changed by %.0f%%.", percent);
    case Reason::BodyGone: return "The body of this piece is no longer in the part. The piece stays as it is.";
    case Reason::BodyDivided: return text("The body of this piece is now %.0f separate bodies. The piece holds all of them.", f.value);
    case Reason::BodiesMerged: return "Two bodies that are pieces of their own are now one body.";
    case Reason::BodyAmbiguous: return "Several equal bodies moved, so it is not clear which one this piece is.";
    case Reason::BodyMoved: return text("The body of this piece moved by %.2f mm within the part.", f.value);
    case Reason::BodyAdded: return text("New separate bodies in the part: %.0f. They are added as parts: ", f.value) + new_bodies(f, plan, true) + ".";
    case Reason::BodyReplaced: return "The new file has no body like this one, but another one: " + replaced_body(f, plan) + ".";
    case Reason::BodyLeftOut: return text("New separate bodies in the part that are not in this project: %.0f ", f.value) + new_bodies(f, plan, false) + ".";
    case Reason::ConnectorSticksOut: return connector + text(" no longer fits, it would stick out by %.1f mm. It is removed from both pieces.", -f.value);
    case Reason::ConnectorNearEdge: return connector + text(" is only %.1f mm from the edge of the part.", f.value);
    }
    return "";
}

}} // namespace Slic3r::Recut
