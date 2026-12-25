#ifndef ONSLICER_CREATE_HPP
#define ONSLICER_CREATE_HPP

#include "Update.hpp"

namespace Onslicer {

struct NewPart
{
    std::string mesh_file;
    int         copies = 1;
};

struct CreateOptions
{
    std::string          template_project; // gives the printer, the filaments and all print settings
    std::vector<NewPart> parts;
    Extras               extras;
    Policy               policy;
    bool                 dry_run = false;
};

// Makes a new project from mesh files. Each file becomes one object, named like the file, so that the reload in the
// app finds it again. The settings are copied from the template byte by byte.
Json create(const std::string &output, const CreateOptions &options);

} // namespace Onslicer

#endif
