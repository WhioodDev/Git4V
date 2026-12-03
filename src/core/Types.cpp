#include "core/Types.h"

#include <sstream>

namespace gitp4 {

bool HasClientOption(const std::string& options, const char* option) {
    std::istringstream ss(options);
    std::string tok;
    while (ss >> tok)
        if (tok == option) return true;
    return false;
}

std::string SetClientOption(const std::string& options, const char* on, const char* off, bool value) {
    std::istringstream ss(options);
    std::string tok, out;
    bool found = false;
    while (ss >> tok) {
        if (tok == on || tok == off) {
            tok = value ? on : off;
            found = true;
        }
        out += (out.empty() ? "" : " ") + tok;
    }
    if (!found) out += (out.empty() ? "" : " ") + std::string(value ? on : off);
    return out;
}

const char* ToString(FileAction a) {
    switch (a) {
        case FileAction::Edit: return "edit";
        case FileAction::Add: return "add";
        case FileAction::Delete: return "delete";
        case FileAction::MoveAdd: return "move/add";
        case FileAction::MoveDelete: return "move/delete";
        case FileAction::Integrate: return "integrate";
        case FileAction::Branch: return "branch";
        default: return "unknown";
    }
}

FileAction FileActionFromP4(const std::string& s) {
    if (s == "edit") return FileAction::Edit;
    if (s == "add") return FileAction::Add;
    if (s == "delete") return FileAction::Delete;
    if (s == "move/add") return FileAction::MoveAdd;
    if (s == "move/delete") return FileAction::MoveDelete;
    if (s == "integrate") return FileAction::Integrate;
    if (s == "branch") return FileAction::Branch;
    return FileAction::Unknown;
}

}  // namespace gitp4
