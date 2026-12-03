// Line diff for the diff viewer. Pure C++17, no platform code, no allocations of the
// whole file more than necessary.
#pragma once
#include <string>
#include <vector>

namespace gitp4 {

struct DiffLine {
    enum class Kind { Same, Added, Removed };
    Kind kind = Kind::Same;
    int oldLine = 0;  // 1-based line number in old text, 0 if Added
    int newLine = 0;  // 1-based line number in new text, 0 if Removed
    std::string text; // without line ending
};

struct DiffHunk {
    int oldStart = 0, oldCount = 0, newStart = 0, newCount = 0;  // like "@@ -a,b +c,d @@"
    std::vector<DiffLine> lines;  // includes context lines
};

struct DiffResult {
    bool binary = false;     // either side looks binary (NUL bytes in first 8 KB)
    bool tooLarge = false;   // either side > maxBytes; no lines produced
    bool identical = false;  // texts equal after line-ending normalisation
    int added = 0, removed = 0;
    std::vector<DiffHunk> hunks;
};

struct DiffOptions {
    int context = 3;
    size_t maxBytes = 8 * 1024 * 1024;
    bool ignoreWhitespace = false;  // compare lines with all whitespace stripped
};

// Normalises CRLF/CR to LF, strips a UTF-8 BOM, then runs a Myers diff over lines.
DiffResult DiffTexts(const std::string& oldText, const std::string& newText,
                     const DiffOptions& opts = {});

// Reads a local file fully (binary mode). Returns false if it can't be read.
bool ReadFileBytes(const std::string& path, std::string& out);

}  // namespace gitp4
