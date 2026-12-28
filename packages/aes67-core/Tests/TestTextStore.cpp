//
// TestTextStore.cpp
// AES67 core
//
// The file one text is kept in: what it says of itself, and what is left when
// a new text cannot be written.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/TextStore.h"
#include "support/TempFolder.h"

#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace AES67;
using AES67::TestSupport::TempFolder;
namespace fs = std::filesystem;
using Status = StoredText::Status;

namespace {

size_t filesIn(const TempFolder& folder) {
    return static_cast<size_t>(std::distance(fs::directory_iterator(folder.path()), {}));
}

/// No file may grow past this while it lives: a disk with that much room.
class RoomFor {
public:
    explicit RoomFor(rlim_t bytes) : signal_(std::signal(SIGXFSZ, SIG_IGN)) {
        ::getrlimit(RLIMIT_FSIZE, &before_);
        rlimit now = before_;
        now.rlim_cur = bytes;
        ::setrlimit(RLIMIT_FSIZE, &now);
    }
    ~RoomFor() {
        ::setrlimit(RLIMIT_FSIZE, &before_);
        std::signal(SIGXFSZ, signal_);
    }

private:
    void (*signal_)(int);
    rlimit before_{};
};

} // namespace

TEST_CASE("Nothing, An Empty Text And One That Cannot Be Seen Are Three Things") {
    const TempFolder folder("textstore-three");
    const fs::path path = folder.path() / "deeper" / "text";
    TextFile file(path.string());
    CHECK(file.read().status == Status::Nothing);

    REQUIRE(file.write("one\ntwo"));   // and makes the folder
    CHECK(file.read().status == Status::Read);
    CHECK(file.read().text == "one\ntwo");
    REQUIRE(file.write(""));
    CHECK(file.read().status == Status::Read);
    CHECK(file.read().text.empty());

    // A link to nothing is there.
    fs::remove(path);
    fs::create_symlink("gone", path);
    CHECK(file.read().status == Status::Unreadable);

    fs::remove(path);
    REQUIRE(file.write("hidden"));
    fs::permissions(path, fs::perms::none);
    if (::geteuid() == 0) {
        MESSAGE("SKIP: this user reads everything");
        return;
    }
    CHECK(file.read().status == Status::Unreadable);
}

TEST_CASE("A Disk That Fills Up Half Way Leaves The Old Text And Nothing Else") {
    const TempFolder folder("textstore-full");
    TextFile file((folder.path() / "text").string());
    const std::string before(300, 'a');
    REQUIRE(file.write(before));
    {
        const RoomFor room(1000);
        CHECK_FALSE(file.write(std::string(5000, 'b')));
    }
    CHECK(file.read().text == before);
    CHECK(filesIn(folder) == 1);
    CHECK(file.write(std::string(5000, 'b')));
    CHECK(file.read().text == std::string(5000, 'b'));
}

TEST_CASE("The New Text Takes The Place Of The Old In One Step") {
    // Whoever has the old file open goes on seeing all of it.
    const TempFolder folder("textstore-step");
    const fs::path path = folder.path() / "text";
    TextFile file(path.string());
    REQUIRE(file.write("old"));
    std::ifstream reader(path);
    REQUIRE(file.write("new"));
    std::string seen;
    reader >> seen;
    CHECK(seen == "old");
    CHECK(filesIn(folder) == 1);

    // What a crash left of an earlier one is not in the way.
    std::ofstream(path.string() + ".tmp") << "a longer text, cut in the mid";
    CHECK(file.write("again"));
    CHECK(file.read().text == "again");
    CHECK(filesIn(folder) == 1);

}

TEST_CASE("In A Folder That Takes No New File The One That Is There Is Written Over") {
    if (::geteuid() == 0) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    const TempFolder folder("textstore-closed");
    const fs::path path = folder.path() / "text";
    TextFile file(path.string());
    REQUIRE(file.write("the old text, and a longer one"));
    bool leftover = false;
    SUBCASE("") {}
    SUBCASE("with what a crash left, which cannot be removed") { leftover = true; }
    if (leftover) std::ofstream(path.string() + ".tmp") << "cut in the mid";
    const size_t files = filesIn(folder);
    fs::permissions(folder.path(), fs::perms::owner_read | fs::perms::owner_exec);
    CHECK(file.write("new"));
    CHECK(file.read().text == "new");
    {
        const RoomFor room(1000);
        CHECK_FALSE(file.write(std::string(5000, 'b')));
    }
    CHECK(file.read().text == "new");
    CHECK(filesIn(folder) == files);

    // One that may not be written either stays as it is, and none is made.
    fs::permissions(path, fs::perms::owner_read);
    CHECK_FALSE(file.write("no"));
    CHECK(file.read().text == "new");
    CHECK_FALSE(TextFile((folder.path() / "other").string()).write("no"));
}

namespace {

/// A file in a folder that takes no new one, and the place where it is whole.
struct ClosedFile {
    TempFolder folder{"textstore-cut"};
    TempFolder places{"textstore-cut-whole"};
    fs::path path{folder.path() / "text"};
    fs::path whole{places.path() / "text.whole"};
    TextFile file{path.string(), whole.string()};

    explicit ClosedFile(const std::string& text) {
        REQUIRE(file.write(text));
        fs::permissions(folder.path(), fs::perms::owner_read | fs::perms::owner_exec);
    }
    std::string onDisk() const { return TextFile(path.string()).read().text; }
};

} // namespace

TEST_CASE("One That Is Written Over Is Whole Somewhere At Every Moment") {
    if (::geteuid() == 0) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    const std::string text(900, 'b');
    ClosedFile closed("old");

    // What is written goes there first. A link shows it: only the link goes.
    std::ofstream(closed.places.path() / "shown") << "earlier";
    fs::create_symlink("shown", closed.whole);
    CHECK(closed.file.write("first"));
    CHECK(TextFile((closed.places.path() / "shown").string()).read().text == "first");
    CHECK_FALSE(fs::is_symlink(closed.whole));

    // What a crash leaves in the middle, and at the very start.
    std::ofstream(closed.whole) << text;
    std::ofstream(closed.path) << text.substr(0, 400);
    CHECK(closed.onDisk() == text.substr(0, 400));
    CHECK(closed.file.read().text == text);
    std::ofstream(closed.path).flush();
    CHECK(closed.onDisk().empty());
    CHECK(closed.file.read().text == text);

    // A process that ends before the next text is whole there, as the system
    // ends one that writes more than it may, has touched neither. The file is
    // one that read() has nothing to log about: the log may be longer than that.
    std::ofstream(closed.path) << "kept";
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_DFL);
        const rlimit room{2000, 2000};
        ::setrlimit(RLIMIT_FSIZE, &room);
        closed.file.write(std::string(50000, 'c'));
        ::_exit(0);
    }
    int status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(closed.onDisk() == "kept");
    CHECK(TextFile(closed.whole.string()).read().text == text);

    // The next one goes ahead, and leaves nothing there.
    CHECK(closed.file.write("new"));
    CHECK(closed.onDisk() == "new");
    CHECK(closed.file.read().text == "new");
    CHECK_FALSE(fs::exists(closed.whole));

    // Also when the folder takes files again.
    std::ofstream(closed.whole) << "new and more";
    CHECK(closed.file.read().text == "new and more");
    fs::permissions(closed.folder.path(), fs::perms::owner_all);
    CHECK(closed.file.read().text == "new and more");
    CHECK(closed.file.write("ne"));
    CHECK(closed.file.read().text == "ne");
}

TEST_CASE("A Whole Text Is For The Write That Was Cut Short, Not For What Came Later") {
    if (::geteuid() == 0) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    ClosedFile closed("old");
    std::ofstream(closed.whole) << "what was being written";

    // The file that is still the old one, one that somebody repaired, and one
    // that has it all already.
    CHECK(closed.file.read().text == "old");
    std::ofstream(closed.path) << "repaired by hand";
    CHECK(closed.file.read().text == "repaired by hand");
    std::ofstream(closed.path) << "what was being written";
    CHECK(closed.file.read().text == "what was being written");

    // Whether this one is cut short cannot be told: nobody may write over it.
    std::ofstream(closed.path) << "what was";
    fs::permissions(closed.whole, fs::perms::none);
    CHECK(closed.file.read().status == Status::Unreadable);
    CHECK_FALSE(closed.file.write("new"));
    CHECK(closed.onDisk() == "what was");
    fs::permissions(closed.whole, fs::perms::owner_all);
    CHECK(closed.file.read().text == "what was being written");

    // Without a place for the whole text it is written over all the same.
    REQUIRE(closed.file.write("new"));
    fs::permissions(closed.places.path(), fs::perms::owner_read | fs::perms::owner_exec);
    CHECK(closed.file.write("newer"));
    CHECK(closed.file.read().text == "newer");
}
TEST_CASE("A Link Stays One, And Who Could Read The Text Still Can") {
    const TempFolder folder("textstore-link");
    fs::create_directories(folder.path() / "elsewhere");
    const fs::path target = folder.path() / "elsewhere" / "real";
    std::ofstream(target) << "old";
    fs::permissions(target, fs::perms(0640));
    fs::create_symlink("elsewhere/real", folder.path() / "second");
    fs::create_symlink(folder.path() / "second", folder.path() / "text");

    TextFile file((folder.path() / "text").string());
    REQUIRE(file.write("new"));
    CHECK(fs::is_symlink(folder.path() / "text"));
    CHECK(fs::is_symlink(folder.path() / "second"));
    CHECK_FALSE(fs::is_symlink(target));
    CHECK(TextFile(target.string()).read().text == "new");
    CHECK(fs::status(target).permissions() == fs::perms(0640));

    // Round in a circle there is nothing to write to.
    fs::create_symlink("b", folder.path() / "a");
    fs::create_symlink("a", folder.path() / "b");
    CHECK_FALSE(TextFile((folder.path() / "a").string()).write("new"));
}
