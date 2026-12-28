//
// TextStore.h
// AES67 core
// Where one text is kept from one run to the next. A file here; whoever has
// another place gives it the same two functions.
//
#pragma once

#include <string>
#include <utility>

namespace AES67 {

/// What a store has. Unreadable is a text that is there, or may be, and that
/// this run cannot see: nobody may take it for none.
struct StoredText {
    enum class Status { Nothing, Unreadable, Read };
    Status status{Status::Nothing};
    std::string text;
};

class TextStore {
public:
    virtual ~TextStore() = default;

    virtual StoredText read() const = 0;
    /// Replaces the text. False, with the one before still there, when it
    /// cannot.
    virtual bool write(const std::string& text) = 0;
};

class TextFile : public TextStore {
public:
    explicit TextFile(std::string path) : path_(std::move(path)) {}

    StoredText read() const override;

    /// Writes a file next to it and gives that one its name, so that a crash or
    /// a full disk leaves the old text or the new one and never a part. Makes
    /// the folder if it has to. Where the path is a link, the file it points to
    /// is the one replaced. In a folder that takes no new file it writes over
    /// the one that is there, which a crash can cut short, and logs that.
    bool write(const std::string& text) override;

private:
    std::string path_;
};

} // namespace AES67
