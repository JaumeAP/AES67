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

TEST_CASE("One That Is Written Over And Cut Short Is Read As It Was Before") {
    if (::geteuid() == 0) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    const TempFolder folder("textstore-cut");
    const TempFolder copies("textstore-cut-copies");
    const fs::path path = folder.path() / "text";
    const std::string before = (copies.path() / "text.before").string();
    TextFile file(path.string(), before);
    const std::string old = "old\n" + std::string(200, 'a');
    REQUIRE(file.write(old));
    fs::permissions(folder.path(), fs::perms::owner_read | fs::perms::owner_exec);

    // Twice in a row, with nothing written in between: a process that ends in
    // the middle, as the system ends one that writes past its limit. The second
    // gets further: it has room for a copy of what the first left.
    for (const rlim_t limit : {rlim_t{500}, rlim_t{2000}}) {
        CAPTURE(limit);
        const pid_t child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            std::signal(SIGXFSZ, SIG_DFL);
            const rlimit room{limit, limit};
            ::setrlimit(RLIMIT_FSIZE, &room);
            file.write(std::string(50000, 'b'));
            ::_exit(0);
        }
        int status = 0;
        REQUIRE(::waitpid(child, &status, 0) == child);
        REQUIRE(WIFSIGNALED(status));
        CHECK(TextFile(path.string()).read().text != old);
        CHECK(file.read().text == old);
    }

    // The place is that file's and no other's.
    CHECK(TextFile((folder.path() / "other").string(), before).read().status == Status::Nothing);

    // The next one goes ahead, and what it wrote counts from then on.
    CHECK(file.write("new"));
    CHECK(file.read().text == "new");
    CHECK(filesIn(copies) == 0);

    // Without a place for the old text it is written over all the same.
    fs::permissions(copies.path(), fs::perms::owner_read | fs::perms::owner_exec);
    CHECK(file.write("newer"));
    CHECK(file.read().text == "newer");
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
