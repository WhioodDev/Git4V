// .p4ignore matcher. See Watch.h for the contract.
//
// Semantics (Perforce .p4ignore, close to .gitignore):
//  - blank lines and lines starting with '#' are skipped
//  - '!' prefix negates; rules are evaluated in order and the LAST matching rule wins
//  - '*' matches anything except '/', '?' one char except '/', '**' any depth,
//    '[abc]' / '[a-z]' / '[!a]' character classes
//  - trailing '/' : only matches directories (and therefore everything under them)
//  - a pattern without any '/' (other than a trailing one) matches a name at any depth
//    below the directory of the ignore file; otherwise it is anchored to that directory
//    (a leading '/' just forces anchoring)
//  - a rule matching a directory also matches everything below that directory
//  - '\' is treated as a path separator (Windows users write patterns like that), not as an escape
//  - matching is case-insensitive on Windows, case-sensitive elsewhere
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "watch/Watch.h"

namespace gitp4 {

namespace {

#ifdef _WIN32
constexpr bool kCaseInsensitive = true;
#else
constexpr bool kCaseInsensitive = false;
#endif

char Fold(char c) {
    if (kCaseInsensitive && c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
    return c;
}

// '\' -> '/', collapse duplicate slashes, drop trailing slash (but keep a lone "/"), fold case.
std::string NormalizePath(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (c == '\\') c = '/';
        if (c == '/' && !out.empty() && out.back() == '/') continue;
        out.push_back(Fold(c));
    }
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

// Glob match of pattern p[pi..] against s[si..]. Both already normalised/case-folded.
bool Glob(const std::string& p, size_t pi, const std::string& s, size_t si) {
    while (pi < p.size()) {
        const char c = p[pi];
        if (c == '*') {
            if (pi + 1 < p.size() && p[pi + 1] == '*') {
                // '**'
                size_t next = pi + 2;
                while (next < p.size() && p[next] == '*') ++next;  // '***' == '**'
                if (next < p.size() && p[next] == '/') {
                    // '**/' : zero or more whole directories
                    for (size_t k = si; k <= s.size(); ++k) {
                        if ((k == si || s[k - 1] == '/') && Glob(p, next + 1, s, k)) return true;
                    }
                    return false;
                }
                for (size_t k = si; k <= s.size(); ++k) {
                    if (Glob(p, next, s, k)) return true;
                }
                return false;
            }
            // single '*': anything but '/'
            for (size_t k = si;; ++k) {
                if (Glob(p, pi + 1, s, k)) return true;
                if (k >= s.size() || s[k] == '/') return false;
            }
        }
        if (si >= s.size()) return false;
        if (c == '?') {
            if (s[si] == '/') return false;
            ++pi;
            ++si;
            continue;
        }
        if (c == '[') {
            size_t j = pi + 1;
            bool neg = false;
            if (j < p.size() && (p[j] == '!' || p[j] == '^')) { neg = true; ++j; }
            size_t close = j;
            if (close < p.size() && p[close] == ']') ++close;  // leading ']' is literal
            while (close < p.size() && p[close] != ']') ++close;
            if (close < p.size()) {
                bool hit = false;
                const char ch = s[si];
                for (size_t k = j; k < close; ++k) {
                    if (k + 2 < close && p[k + 1] == '-') {
                        if (ch >= p[k] && ch <= p[k + 2]) hit = true;
                        k += 2;
                    } else if (p[k] == ch) {
                        hit = true;
                    }
                }
                if (hit == neg || ch == '/') return false;
                pi = close + 1;
                ++si;
                continue;
            }
            // unterminated '[' -> literal
        }
        if (c != s[si]) return false;
        ++pi;
        ++si;
    }
    return si == s.size();
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

}  // namespace

struct P4Ignore::Rule {
    std::string baseDir;   // normalised, no trailing '/'
    std::string pattern;   // normalised, no leading/trailing '/'
    bool negate = false;
    bool dirOnly = false;
    bool anchored = false;  // matches against the whole relative path, not a single name
};

void P4Ignore::AddPatterns(const std::string& baseDir, const std::vector<std::string>& lines) {
    const std::string base = NormalizePath(baseDir);
    for (const std::string& raw : lines) {
        std::string line = Trim(raw);
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
            line = Trim(line.substr(3));  // UTF-8 BOM
        }
        if (line.empty() || line[0] == '#') continue;

        auto rule = std::make_shared<Rule>();
        rule->baseDir = base;
        if (line[0] == '!') {
            rule->negate = true;
            line = Trim(line.substr(1));
        }
        for (char& c : line) {
            if (c == '\\') c = '/';
            c = Fold(c);
        }
        if (!line.empty() && line.back() == '/') {
            rule->dirOnly = true;
            while (!line.empty() && line.back() == '/') line.pop_back();
        }
        if (!line.empty() && line[0] == '/') {
            rule->anchored = true;
            size_t b = 0;
            while (b < line.size() && line[b] == '/') ++b;
            line = line.substr(b);
        }
        if (line.find('/') != std::string::npos) rule->anchored = true;
        if (line.empty()) continue;  // "/" or "!" alone: nothing sensible to match
        rule->pattern = line;
        rules_.push_back(std::move(rule));
    }
}

bool P4Ignore::IsIgnored(const std::string& absPath, bool isDirectory) const {
    if (rules_.empty()) return false;
    const std::string path = NormalizePath(absPath);
    bool ignored = false;

    for (const auto& rp : rules_) {
        const Rule& r = *rp;
        // Relative path below the rule's base directory.
        std::string rel;
        if (r.baseDir == "/") {
            if (path.size() < 2 || path[0] != '/') continue;
            rel = path.substr(1);
        } else {
            if (path.size() <= r.baseDir.size() + 1) continue;
            if (path.compare(0, r.baseDir.size(), r.baseDir) != 0) continue;
            if (path[r.baseDir.size()] != '/') continue;
            rel = path.substr(r.baseDir.size() + 1);
        }
        if (rel.empty()) continue;

        // Walk every prefix of rel ("a", "a/b", "a/b/c"). Prefixes before the last are
        // directories; the full path is a directory iff isDirectory.
        bool matched = false;
        size_t start = 0;
        while (!matched) {
            const size_t slash = rel.find('/', start);
            const bool last = slash == std::string::npos;
            const size_t end = last ? rel.size() : slash;
            const bool isDir = last ? isDirectory : true;
            if (!r.dirOnly || isDir) {
                if (r.anchored) {
                    matched = Glob(r.pattern, 0, rel.substr(0, end), 0);
                } else {
                    matched = Glob(r.pattern, 0, rel.substr(start, end - start), 0);
                }
            }
            if (last) break;
            start = slash + 1;
        }
        if (matched) ignored = !r.negate;
    }
    return ignored;
}

void P4Ignore::Load(const std::string& root, const std::string& fileName) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path rootPath = fs::u8path(root);
    if (!fs::is_directory(rootPath, ec)) return;

    // Safety valves for very large / pathological trees.
    constexpr size_t kMaxDirs = 200000;
    constexpr size_t kMaxDepth = 64;
    size_t visited = 0;

    struct Item { fs::path dir; size_t depth; };
    std::vector<Item> stack;
    stack.push_back({rootPath, 0});
    while (!stack.empty() && visited < kMaxDirs) {
        Item item = std::move(stack.back());
        stack.pop_back();
        ++visited;

        // 1) Load this directory's ignore file first, so it can exclude its own subdirectories.
        const fs::path ignoreFile = item.dir / fs::u8path(fileName);
        if (fs::is_regular_file(ignoreFile, ec)) {
            std::ifstream in(ignoreFile, std::ios::binary);
            if (in) {
                std::vector<std::string> lines;
                std::string line;
                while (std::getline(in, line)) lines.push_back(line);
                AddPatterns(item.dir.u8string(), lines);
            }
        }
        if (item.depth >= kMaxDepth) continue;

        // 2) Queue subdirectories that are not ignored. Symlinks / junctions are not followed.
        fs::directory_iterator it(item.dir, fs::directory_options::skip_permission_denied, ec);
        if (ec) { ec.clear(); continue; }
        std::vector<fs::path> subdirs;
        for (fs::directory_iterator endIt; it != endIt; it.increment(ec)) {
            if (ec) { ec.clear(); break; }
            const fs::directory_entry& e = *it;
            if (e.is_symlink(ec)) { ec.clear(); continue; }
            if (!e.is_directory(ec)) { ec.clear(); continue; }
            if (IsIgnored(e.path().u8string(), true)) continue;
            subdirs.push_back(e.path());
        }
        // Push in reverse so directories are visited in iteration order (parents before children
        // either way, which is what matters for rule order).
        for (auto s = subdirs.rbegin(); s != subdirs.rend(); ++s) stack.push_back({*s, item.depth + 1});
    }
}

}  // namespace gitp4
