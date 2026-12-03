// DecideCheckout: pure decision logic for "no manual checkout". See Watch.h.
#include <cctype>
#include <string>

#include "watch/Watch.h"

namespace gitp4 {

namespace {

std::string FileNameOf(const std::string& path) {
    const size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

bool EndsWithNoCase(const std::string& s, const char* suffix) {
    const std::string suf(suffix);
    if (s.size() < suf.size()) return false;
    for (size_t i = 0; i < suf.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(s[s.size() - suf.size() + i]);
        const unsigned char b = static_cast<unsigned char>(suf[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

// Editor temp/backup files that are never worth a checkout: "foo~", "*.tmp", "*.swp", vim's "4913".
bool IsEditorTemp(const std::string& path) {
    const std::string name = FileNameOf(path);
    if (name.empty()) return false;
    if (name.back() == '~') return true;
    if (name == "4913") return true;
    return EndsWithNoCase(name, ".tmp") || EndsWithNoCase(name, ".swp");
}

std::string Join(const std::vector<std::string>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += ", ";
        out += v[i];
    }
    return out;
}

}  // namespace

CheckoutDecision DecideCheckout(const std::string& path,
                                const FileEntry* fstat,
                                bool existsOnDisk,
                                const P4Ignore& ignore) {
    using Kind = CheckoutDecision::Kind;
    CheckoutDecision d;
    d.path = path;

    if (IsEditorTemp(path)) {
        d.kind = Kind::Ignore;
        d.reason = "Editor temporary file";
        return d;
    }
    if (ignore.IsIgnored(path, false)) {
        d.kind = Kind::Ignore;
        d.reason = "Ignored by .p4ignore";
        return d;
    }
    if (!fstat) {
        if (existsOnDisk) {
            d.kind = Kind::NewFile;
            d.reason = "Not in depot (new file)";
        } else {
            d.kind = Kind::Ignore;
            d.reason = "Not in depot and not on disk";
        }
        return d;
    }
    if (fstat->opened) {
        d.kind = Kind::Ignore;
        d.reason = "Already opened by you";
        return d;
    }
    if (!existsOnDisk) {
        d.kind = Kind::Deleted;
        d.reason = "Deleted locally";
        return d;
    }
    if (fstat->exclusive && (fstat->otherLock || !fstat->otherOpen.empty())) {
        d.kind = Kind::Conflict;
        d.reason = fstat->otherOpen.empty()
                       ? std::string("Exclusive file locked by another user")
                       : "Opened exclusively by " + Join(fstat->otherOpen);
        return d;
    }
    if (fstat->exclusive && fstat->needsSync) {
        // Locking an out-of-date exclusive file would make your edit unmergeable: the newer
        // revision can't be merged into a binary. Don't take the lock; tell the user.
        d.kind = Kind::Conflict;
        d.reason = "Exclusive file is out of date (a newer revision #" + std::to_string(fstat->headRev) +
                   " is on the server, you have #" + std::to_string(fstat->haveRev) +
                   "). Your edit is based on an old version and can't be merged - Pull first and redo the change.";
        return d;
    }
    if (fstat->exclusive) {
        d.kind = Kind::AutoEditLocked;
        d.reason = "Exclusive file: checking out to take the lock";
        return d;
    }
    d.kind = Kind::AutoEdit;
    d.reason = fstat->otherOpen.empty()
                   ? std::string("Modified")
                   : "Modified (also opened by " + Join(fstat->otherOpen) + "; not exclusive, may need resolve)";
    return d;
}

}  // namespace gitp4
