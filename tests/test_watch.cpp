#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "Test.h"
#include "watch/Watch.h"

using namespace gitp4;
using Kind = CheckoutDecision::Kind;

namespace {
P4Ignore Make(const std::vector<std::string>& lines, const std::string& base = "/ws") {
    P4Ignore ig;
    ig.AddPatterns(base, lines);
    return ig;
}
}  // namespace

TEST(P4Ignore_empty_ignores_nothing) {
    P4Ignore ig;
    CHECK(!ig.IsIgnored("/ws/a.cpp"));
    auto ig2 = Make({"", "   ", "# comment", "#*.cpp"});
    CHECK(!ig2.IsIgnored("/ws/a.cpp"));
}

TEST(P4Ignore_star_any_depth) {
    auto ig = Make({"*.obj"});
    CHECK(ig.IsIgnored("/ws/a.obj"));
    CHECK(ig.IsIgnored("/ws/x/y/z/a.obj"));
    CHECK(!ig.IsIgnored("/ws/a.obj.txt"));
    CHECK(!ig.IsIgnored("/ws/a.cpp"));
    CHECK(!ig.IsIgnored("/other/a.obj"));  // outside base dir
    CHECK(!ig.IsIgnored("/wsx/a.obj"));    // prefix but not a sub dir
}

TEST(P4Ignore_star_does_not_cross_slash) {
    auto ig = Make({"src/*.h"});
    CHECK(ig.IsIgnored("/ws/src/a.h"));
    CHECK(!ig.IsIgnored("/ws/src/sub/a.h"));
    CHECK(!ig.IsIgnored("/ws/x/src/a.h"));  // contains '/', so anchored
}

TEST(P4Ignore_question_and_class) {
    auto ig = Make({"file?.txt", "log[0-9].txt", "v[!a].dat"});
    CHECK(ig.IsIgnored("/ws/file1.txt"));
    CHECK(!ig.IsIgnored("/ws/file12.txt"));
    CHECK(ig.IsIgnored("/ws/log7.txt"));
    CHECK(!ig.IsIgnored("/ws/logx.txt"));
    CHECK(ig.IsIgnored("/ws/vb.dat"));
    CHECK(!ig.IsIgnored("/ws/va.dat"));
}

TEST(P4Ignore_double_star) {
    auto ig = Make({"a/**/b.txt", "logs/**", "**/cache"});
    CHECK(ig.IsIgnored("/ws/a/b.txt"));
    CHECK(ig.IsIgnored("/ws/a/x/b.txt"));
    CHECK(ig.IsIgnored("/ws/a/x/y/b.txt"));
    CHECK(!ig.IsIgnored("/ws/q/a/b.txt"));
    CHECK(ig.IsIgnored("/ws/logs/1.log"));
    CHECK(ig.IsIgnored("/ws/logs/deep/1.log"));
    CHECK(ig.IsIgnored("/ws/cache/file"));
    CHECK(ig.IsIgnored("/ws/x/y/cache/file"));
    CHECK(ig.IsIgnored("/ws/x/cache", true));
}

TEST(P4Ignore_leading_slash_anchors) {
    auto ig = Make({"/build"});
    CHECK(ig.IsIgnored("/ws/build", true));
    CHECK(ig.IsIgnored("/ws/build/out.exe"));
    CHECK(!ig.IsIgnored("/ws/src/build/out.exe"));
    auto ig2 = Make({"build"});
    CHECK(ig2.IsIgnored("/ws/src/build/out.exe"));  // unanchored: any depth
}

TEST(P4Ignore_dir_only) {
    auto ig = Make({"Temp/", "Library/"});
    CHECK(ig.IsIgnored("/ws/Temp", true));
    CHECK(!ig.IsIgnored("/ws/Temp", false));     // a file called Temp is not ignored
    CHECK(ig.IsIgnored("/ws/Temp/a.txt"));        // under it: yes
    CHECK(ig.IsIgnored("/ws/Game/Library/x/y.asset"));
    CHECK(!ig.IsIgnored("/ws/Game/LibraryX/y.asset"));
}

TEST(P4Ignore_negation_last_match_wins) {
    auto ig = Make({"*.log", "!keep.log"});
    CHECK(ig.IsIgnored("/ws/a.log"));
    CHECK(!ig.IsIgnored("/ws/keep.log"));
    CHECK(!ig.IsIgnored("/ws/d/keep.log"));
    auto ig2 = Make({"!keep.log", "*.log"});  // order matters
    CHECK(ig2.IsIgnored("/ws/keep.log"));
    auto ig3 = Make({"bin/", "!bin/readme.txt"});
    CHECK(ig3.IsIgnored("/ws/bin/a.dll"));
    CHECK(!ig3.IsIgnored("/ws/bin/readme.txt"));
}

TEST(P4Ignore_backslashes_and_crlf) {
    auto ig = Make({"Saved\\Logs\\\r", "*.tmp  \r"}, "C:\\Proj\\");
    CHECK(ig.IsIgnored("C:\\Proj\\Saved\\Logs\\a.txt"));
    CHECK(ig.IsIgnored("C:/Proj/Saved/Logs/a.txt"));
    CHECK(ig.IsIgnored("C:\\Proj\\x\\y.tmp"));
    CHECK(!ig.IsIgnored("C:\\Proj\\Saved\\a.txt"));
}

TEST(P4Ignore_nested_base_dir) {
    P4Ignore ig;
    ig.AddPatterns("/ws", {"*.bak"});
    ig.AddPatterns("/ws/sub", {"/local.txt", "!important.bak"});
    CHECK(ig.IsIgnored("/ws/a.bak"));
    CHECK(!ig.IsIgnored("/ws/sub/important.bak"));
    CHECK(ig.IsIgnored("/ws/important.bak"));
    CHECK(ig.IsIgnored("/ws/sub/local.txt"));
    CHECK(!ig.IsIgnored("/ws/local.txt"));
    CHECK(!ig.IsIgnored("/ws/sub/x/local.txt"));
}

TEST(P4Ignore_case) {
    auto ig = Make({"*.PNG", "Binaries/"});
#ifdef _WIN32
    CHECK(ig.IsIgnored("/ws/a.png"));
    CHECK(ig.IsIgnored("/WS/BINARIES/x.dll"));
#else
    CHECK(!ig.IsIgnored("/ws/a.png"));
    CHECK(ig.IsIgnored("/ws/a.PNG"));
    CHECK(!ig.IsIgnored("/ws/binaries/x.dll"));
    CHECK(ig.IsIgnored("/ws/Binaries/x.dll"));
#endif
}

TEST(P4Ignore_load_from_disk) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) / "gitp4_test_watch_load";
    fs::remove_all(root, ec);
    fs::create_directories(root / "sub" / "deep", ec);
    fs::create_directories(root / "Intermediate" / "x", ec);
    { std::ofstream(root / ".p4ignore") << "# top\r\n*.obj\r\nIntermediate/\r\n"; }
    { std::ofstream(root / "sub" / ".p4ignore") << "!keep.obj\n/only_here.txt\n"; }
    // This one is inside an ignored dir and must NOT be loaded.
    { std::ofstream(root / "Intermediate" / ".p4ignore") << "*.cpp\n"; }

    P4Ignore ig;
    ig.Load(root.u8string());
    const std::string r = root.u8string();
    CHECK(ig.IsIgnored(r + "/a.obj"));
    CHECK(ig.IsIgnored(r + "/sub/deep/a.obj"));
    CHECK(!ig.IsIgnored(r + "/sub/keep.obj"));
    CHECK(ig.IsIgnored(r + "/keep.obj"));
    CHECK(ig.IsIgnored(r + "/sub/only_here.txt"));
    CHECK(!ig.IsIgnored(r + "/sub/deep/only_here.txt"));
    CHECK(ig.IsIgnored(r + "/Intermediate/x/y.bin"));
    CHECK(!ig.IsIgnored(r + "/src/main.cpp"));  // Intermediate/.p4ignore was skipped

    P4Ignore missing;
    missing.Load((root / "does_not_exist").u8string());  // must not throw
    CHECK(!missing.IsIgnored(r + "/a.obj"));
    fs::remove_all(root, ec);
}

// ---- DecideCheckout -----------------------------------------------------------------

namespace {
FileEntry Entry(bool exclusive) {
    FileEntry e;
    e.depotPath = "//depot/Game/x";
    e.fileType = exclusive ? "binary+l" : "text";
    e.exclusive = exclusive;
    e.haveRev = e.headRev = 3;
    return e;
}
}  // namespace

TEST(Checkout_ignored) {
    auto ig = Make({"*.log"});
    FileEntry e = Entry(false);
    auto d = DecideCheckout("/ws/a.log", &e, true, ig);
    CHECK(d.kind == Kind::Ignore);
    CHECK_EQ(d.path, std::string("/ws/a.log"));
}

TEST(Checkout_editor_temp_files) {
    P4Ignore ig;
    FileEntry e = Entry(false);
    CHECK(DecideCheckout("/ws/a.cpp~", &e, true, ig).kind == Kind::Ignore);
    CHECK(DecideCheckout("/ws/a.TMP", nullptr, true, ig).kind == Kind::Ignore);
    CHECK(DecideCheckout("/ws/.a.cpp.swp", nullptr, true, ig).kind == Kind::Ignore);
    CHECK(DecideCheckout("/ws/src/4913", nullptr, true, ig).kind == Kind::Ignore);
    // Not auto-ignored without a .p4ignore rule:
    CHECK(DecideCheckout("/ws/.vs/x.db", nullptr, true, ig).kind == Kind::NewFile);
    CHECK(DecideCheckout("/ws/Library/a.asset", nullptr, true, ig).kind == Kind::NewFile);
    CHECK(DecideCheckout("/ws/Temp/a.bin", nullptr, true, ig).kind == Kind::NewFile);
    CHECK(DecideCheckout("/ws/49130", nullptr, true, ig).kind == Kind::NewFile);
}

TEST(Checkout_new_and_vanished) {
    P4Ignore ig;
    CHECK(DecideCheckout("/ws/new.cpp", nullptr, true, ig).kind == Kind::NewFile);
    CHECK(DecideCheckout("/ws/gone.cpp", nullptr, false, ig).kind == Kind::Ignore);
}

TEST(Checkout_already_opened) {
    P4Ignore ig;
    FileEntry e = Entry(true);
    e.opened = true;
    e.otherOpen = {"jan@JAN_PC"};
    CHECK(DecideCheckout("/ws/a.png", &e, true, ig).kind == Kind::Ignore);
    CHECK(DecideCheckout("/ws/a.png", &e, false, ig).kind == Kind::Ignore);
}

TEST(Checkout_deleted) {
    P4Ignore ig;
    FileEntry e = Entry(true);
    e.otherOpen = {"jan@JAN_PC"};
    CHECK(DecideCheckout("/ws/a.png", &e, false, ig).kind == Kind::Deleted);
}

TEST(Checkout_conflict) {
    P4Ignore ig;
    FileEntry e = Entry(true);
    e.otherOpen = {"jan@JAN_PC"};
    auto d = DecideCheckout("/ws/a.png", &e, true, ig);
    CHECK(d.kind == Kind::Conflict);
    CHECK(d.reason.find("jan@JAN_PC") != std::string::npos);

    FileEntry l = Entry(true);
    l.otherLock = true;
    auto d2 = DecideCheckout("/ws/a.png", &l, true, ig);
    CHECK(d2.kind == Kind::Conflict);
    CHECK(!d2.reason.empty());
}

TEST(Checkout_auto_edit_locked) {
    P4Ignore ig;
    FileEntry e = Entry(true);
    CHECK(DecideCheckout("/ws/a.uasset", &e, true, ig).kind == Kind::AutoEditLocked);
}

TEST(Checkout_stale_exclusive_is_conflict) {
    P4Ignore ig;
    FileEntry e = Entry(true);
    e.haveRev = 3;
    e.headRev = 4;
    e.needsSync = true;
    auto d = DecideCheckout("/ws/a.uasset", &e, true, ig);
    CHECK(d.kind == Kind::Conflict);
    CHECK(d.reason.find("out of date") != std::string::npos);
    // not exclusive + out of date: a normal edit (resolve later) is fine
    FileEntry t = Entry(false);
    t.needsSync = true;
    CHECK(DecideCheckout("/ws/a.cpp", &t, true, ig).kind == Kind::AutoEdit);
}

TEST(Checkout_auto_edit) {
    P4Ignore ig;
    FileEntry e = Entry(false);
    auto d = DecideCheckout("/ws/a.cpp", &e, true, ig);
    CHECK(d.kind == Kind::AutoEdit);
    e.otherOpen = {"jan@JAN_PC", "kim@KIM_LAPTOP"};
    e.otherLock = false;
    auto d2 = DecideCheckout("/ws/a.cpp", &e, true, ig);
    CHECK(d2.kind == Kind::AutoEdit);
    CHECK(d2.reason.find("jan@JAN_PC") != std::string::npos);
    CHECK(d2.reason.find("kim@KIM_LAPTOP") != std::string::npos);
}

TEST(FileWatcher_smoke) {
    FileWatcher w;
#ifndef _WIN32
    CHECK(!w.Start("/tmp"));
    CHECK(!w.Running());
    CHECK(w.PollChanges().empty());
#endif
    w.Stop();
    w.Stop();
}
