#ifndef ONSLICER_CREATE_HPP
#define ONSLICER_CREATE_HPP

#include "NewObjects.hpp"

namespace Onslicer {

struct CreateOptions
{
    std::string          template_project; // gives the printer, the filaments and all print settings
    std::vector<NewPart> parts;
    std::string          one_object; // its name when all files become parts of one object
    Extras               extras;
    Policy               policy;
    bool                 dry_run = false;
};

// Makes a new project from mesh files. Each file becomes one object, named like the file, so that the reload in the
// app finds it again. The settings are copied from the template byte by byte.
Json create(const std::string &output, const CreateOptions &options);

} // namespace Onslicer

#endif
