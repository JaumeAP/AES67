//
// TextStore.h
// AES67 core
// Where one text is kept from one run to the next. A file here; whoever has
// another place gives it the same two functions.
//
#pragma once

#include <optional>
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
    /// `beforePath` is where the old text is kept while the file is written
    /// over: a place that takes files when the folder of this one does not.
    explicit TextFile(std::string path, std::string beforePath = "")
        : path_(std::move(path)), beforePath_(std::move(beforePath)) {}

    /// What the last write() left. After one that was cut short, the text from
    /// before it, for as long as beforePath has that.
    StoredText read() const override;

    /// Writes a file next to it and gives that one its name, so that a crash or
    /// a full disk leaves the old text or the new one and never a part. Makes
    /// the folder if it has to. Where the path is a link, the file it points to
    /// is the one replaced. In a folder that takes no new file it writes over
    /// the one that is there, and logs that. A crash can cut that one short,
    /// which read() makes good unless beforePath takes no file either.
    bool write(const std::string& text) override;

private:
    bool writeInPlace(const std::string& target, const std::string& text);
    /// What a write that was cut short was to replace. Nothing when none was.
    std::optional<std::string> textBefore() const;
    /// The file is whole. False when what beforePath has cannot be removed,
    /// which read() would go on giving.
    bool dropTextBefore();

    std::string path_;
    std::string beforePath_;
};

} // namespace AES67
