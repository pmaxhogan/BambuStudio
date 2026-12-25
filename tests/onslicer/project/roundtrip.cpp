// Writes a project again without changing anything, in one of two ways:
//   load-store   load_bbs_3mf, then store_bbs_3mf with the flags of the official command line
//   gui-flags    the same with the flags of a menu save
//   copy         every archive entry copied as it is
// Usage: onslicer_roundtrip <mode> <in.3mf> <out.3mf> <scratch folder>
#include "onslicer/Project.hpp"

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <cstdio>
#include <iostream>

using namespace Slic3r;

static int load_store(const std::string &in, const std::string &out, bool gui)
{
    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Enable);
    PlateDataPtrs             plates;
    std::vector<Preset *>     presets;
    bool                      is_bambu = false;
    Semver                    version;
    if (!load_bbs_3mf(in.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bambu, &version, nullptr,
                      LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::LoadAuxiliary | LoadStrategy::AddDefaultInstances)) {
        std::cerr << "load failed\n";
        return 2;
    }
    // The app finds out by position which plate an instance is on. That code is part of the GUI, so take the
    // answer from the file instead.
    const Onslicer::Project project(in);
    if (project.objects().size() != model.objects.size()) {
        std::cerr << "object count differs: " << project.objects().size() << " in the file, " << model.objects.size() << " loaded\n";
        return 3;
    }
    for (PlateData *plate : plates)
        for (const Onslicer::Plate &p : project.plates())
            if (p.index == plate->plate_index + 1)
                for (const auto &[id, position] : p.instances)
                    for (size_t i = 0; i < project.objects().size(); ++i)
                        if (project.objects()[i].id == id)
                            plate->objects_and_instances.emplace_back(int(i), position);

    std::cout << "{\"substitutions\":" << substitutions.substitutions.size() << ",\"unrecognized\":" << substitutions.unrecogized_keys.size() << "}\n";
    StoreParams params;
    params.path            = out.c_str();
    params.model           = &model;
    params.config          = &config;
    params.project_presets = presets;
    params.plate_data_list = plates;
    params.strategy        = SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh;
    params.strategy        = params.strategy | (gui ? SaveStrategy::Zip64 : SaveStrategy::WithGcode | SaveStrategy::UseLoadedId);
    const bool ok          = store_bbs_3mf(params);
    release_PlateData_list(plates);
    return ok ? 0 : 4;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        std::cerr << "usage: onslicer_roundtrip load-store|gui-flags|copy <in.3mf> <out.3mf> <scratch folder>\n";
        return 1;
    }
    const std::string mode = argv[1];
    set_logging_level(1);
    set_temporary_dir(argv[4]); // never the folder in which a running app keeps its open projects
    try {
        if (mode == "copy") {
            Onslicer::rewrite_zip(Onslicer::ZipReader(argv[2]), argv[3], {});
            return 0;
        }
        return load_store(argv[2], argv[3], mode == "gui-flags");
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 5;
    }
}
