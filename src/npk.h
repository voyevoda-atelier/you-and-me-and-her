// NPK3 archives of the Nitroplus Diesel engine (read-only).
//
// Layout (see docs/original-engine.md): "NPK3", u32 minor, 16-byte IV, u32 count,
// u32 index size, AES-256-CBC encrypted index, then encrypted segments,
// zstd-compressed when the stored size is smaller than the real size.
#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace diesel {

using Bytes = std::vector<uint8_t>;

struct NpkSegment {
    int64_t offset;
    uint32_t aligned_size;   // encrypted size (multiple of 16)
    uint32_t stored_size;    // size after decryption, before decompression
    uint32_t size;           // final size
};

// Read-only random access to one file of the game: whole in memory, or read
// from its archive one segment at a time (movies reach 200 MB). One stream is
// not shared between threads; open one per reader.
class DataStream {
public:
    virtual ~DataStream() = default;
    virtual int64_t size() const = 0;
    // Copies up to n bytes from pos; returns the count (0 at the end, -1 on error).
    virtual int64_t read_at(int64_t pos, uint8_t* dst, int64_t n) = 0;
};
std::shared_ptr<DataStream> memory_stream(std::shared_ptr<const Bytes> data);

struct NpkEntry {
    std::string name;        // as stored, '/' separators
    uint32_t size = 0;
    uint8_t sha256[32] = {};
    std::vector<NpkSegment> segments;
};

class NpkArchive {
public:
    // Tries each key until the index decodes; returns null on failure.
    static std::unique_ptr<NpkArchive> open(const std::string& path,
                                            const std::vector<Bytes>& keys,
                                            std::string* error = nullptr);
    ~NpkArchive();

    const std::string& path() const { return path_; }
    const std::vector<NpkEntry>& entries() const { return entries_; }
    const NpkEntry* find(const std::string& name) const;  // case-insensitive
    bool read(const NpkEntry& e, Bytes& out, std::string* error = nullptr);
    // Segment by segment, through a file handle of its own.
    std::shared_ptr<DataStream> open_stream(const NpkEntry& e) const;

private:
    NpkArchive() = default;
    bool load_index(const Bytes& key, std::string* error);

    std::string path_;
    FILE* file_ = nullptr;
    uint8_t iv_[16] = {};
    Bytes key_;
    std::vector<NpkEntry> entries_;
    std::unordered_map<std::string, size_t> by_name_;  // lowercase
};

// Candidate archive keys taken from the game's own executable (32-bit
// Windows); NpkArchive::open keeps the one that decodes the archive's index.
std::vector<Bytes> keys_from_executable(const Bytes& exe);

// Lower-cases ASCII and turns '\\' into '/'.
std::string normalize_path(const std::string& p);

// The game's data: archives mounted in order, later ones win.
class Vfs {
public:
    bool mount(const std::string& path, std::string* error = nullptr);
    bool exists(const std::string& name) const;
    bool read(const std::string& name, Bytes& out, std::string* error = nullptr);
    std::shared_ptr<DataStream> open_stream(const std::string& name) const;  // null if absent
    size_t archive_count() const { return archives_.size(); }

    // The archive key is not shipped with the engine: it comes from the
    // game's own executable (*.exe in `dir`), see keys_from_executable().
    // Returns the number of candidate keys; `log` gets one line per executable.
    size_t find_keys(const std::string& dir, std::string* log = nullptr);
    size_t key_count() const { return keys_.size(); }

private:
    std::vector<Bytes> keys_;
    std::vector<std::unique_ptr<NpkArchive>> archives_;
};

}  // namespace diesel
