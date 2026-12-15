#include "npk.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <filesystem>
#include <map>

#include <zstd.h>

extern "C" {
#include "aes.h"
}

namespace diesel {

namespace {

uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool decrypt(const Bytes& key, const uint8_t iv[16], Bytes& buf) {
    if (buf.empty() || buf.size() % 16) return false;
    AES_ctx ctx;
    AES_init_ctx_iv(&ctx, key.data(), iv);
    AES_CBC_decrypt_buffer(&ctx, buf.data(), buf.size());
    // PKCS#7 padding
    uint8_t pad = buf.back();
    if (pad == 0 || pad > 16 || pad > buf.size()) return false;
    for (size_t i = buf.size() - pad; i < buf.size(); ++i)
        if (buf[i] != pad) return false;
    buf.resize(buf.size() - pad);
    return true;
}

void set_error(std::string* e, const std::string& msg) {
    if (e) *e = msg;
}

}  // namespace

std::string normalize_path(const std::string& p) {
    std::string s = p;
    for (char& c : s) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = char(c + 32);
    }
    return s;
}

std::unique_ptr<NpkArchive> NpkArchive::open(const std::string& path,
                                             const std::vector<Bytes>& keys,
                                             std::string* error) {
    std::unique_ptr<NpkArchive> a(new NpkArchive);
    a->path_ = path;
    a->file_ = fopen(path.c_str(), "rb");
    if (!a->file_) {
        set_error(error, "cannot open " + path);
        return nullptr;
    }
    std::string last = "no key (the game's .exe was not found)";
    for (const Bytes& k : keys) {
        if (a->load_index(k, &last)) return a;
    }
    set_error(error, path + ": " + last);
    return nullptr;
}

NpkArchive::~NpkArchive() {
    if (file_) fclose(file_);
}

bool NpkArchive::load_index(const Bytes& key, std::string* error) {
    uint8_t hdr[0x20];
    fseek(file_, 0, SEEK_SET);
    if (fread(hdr, 1, sizeof hdr, file_) != sizeof hdr) {
        set_error(error, "short header");
        return false;
    }
    if (memcmp(hdr, "NPK3", 4) != 0) {
        set_error(error, "not an NPK3 archive");
        return false;
    }
    memcpy(iv_, hdr + 8, 16);
    uint32_t count = rd32(hdr + 0x18), tsize = rd32(hdr + 0x1C);
    Bytes t(tsize);
    if (fread(t.data(), 1, tsize, file_) != tsize) {
        set_error(error, "short index");
        return false;
    }
    if (!decrypt(key, iv_, t)) {
        set_error(error, "index does not decrypt (wrong key: is the .exe from the same edition?)");
        return false;
    }
    std::vector<NpkEntry> entries;
    size_t p = 0;
    auto need = [&](size_t n) { return p + n <= t.size(); };
    while (p + 1 < t.size()) {
        NpkEntry e;
        if (!need(3)) break;
        p += 1;  // segmentation mode
        uint16_t n = uint16_t(t[p] | t[p + 1] << 8);
        p += 2;
        if (!need(n + 4 + 32 + 4)) break;
        e.name.assign(reinterpret_cast<const char*>(&t[p]), n);
        p += n;
        e.size = rd32(&t[p]);
        p += 4;
        memcpy(e.sha256, &t[p], 32);
        p += 32;
        uint32_t nseg = rd32(&t[p]);
        p += 4;
        if (!need(size_t(nseg) * 20)) break;
        for (uint32_t i = 0; i < nseg; ++i) {
            NpkSegment s;
            s.offset = int64_t(rd32(&t[p])) | int64_t(rd32(&t[p + 4])) << 32;
            s.aligned_size = rd32(&t[p + 8]);
            s.stored_size = rd32(&t[p + 12]);
            s.size = rd32(&t[p + 16]);
            e.segments.push_back(s);
            p += 20;
        }
        entries.push_back(std::move(e));
    }
    if (entries.size() != count) {
        set_error(error, "index entry count mismatch (wrong key?)");
        return false;
    }
    key_ = key;
    entries_ = std::move(entries);
    by_name_.clear();
    for (size_t i = 0; i < entries_.size(); ++i) by_name_[normalize_path(entries_[i].name)] = i;
    return true;
}

const NpkEntry* NpkArchive::find(const std::string& name) const {
    auto it = by_name_.find(normalize_path(name));
    return it == by_name_.end() ? nullptr : &entries_[it->second];
}

namespace {

// Reads, decrypts and (when stored compressed) unpacks one segment into
// `out` (s.size bytes); `buf` is scratch space.
bool decode_segment(FILE* f, const Bytes& key, const uint8_t iv[16], const NpkSegment& s, uint8_t* out,
                    Bytes& buf, const std::string& name, std::string* error) {
    buf.resize(s.aligned_size);
    if (fseeko(f, s.offset, SEEK_SET) != 0 || fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        set_error(error, name + ": read error");
        return false;
    }
    if (!decrypt(key, iv, buf)) {
        set_error(error, name + ": decryption error");
        return false;
    }
    if (s.stored_size < s.size) {
        size_t r = ZSTD_decompress(out, s.size, buf.data(), buf.size());
        if (ZSTD_isError(r) || r != s.size) {
            set_error(error, name + ": zstd error");
            return false;
        }
    } else {
        if (buf.size() != s.size) {
            set_error(error, name + ": segment size mismatch");
            return false;
        }
        memcpy(out, buf.data(), buf.size());
    }
    return true;
}

class MemoryStream : public DataStream {
public:
    explicit MemoryStream(std::shared_ptr<const Bytes> d) : d_(std::move(d)) {}
    int64_t size() const override { return d_ ? int64_t(d_->size()) : 0; }
    int64_t read_at(int64_t pos, uint8_t* dst, int64_t n) override {
        if (pos < 0 || n < 0) return -1;
        int64_t left = size() - pos;
        if (left <= 0) return 0;
        n = std::min(n, left);
        memcpy(dst, d_->data() + pos, size_t(n));
        return n;
    }

private:
    std::shared_ptr<const Bytes> d_;
};

// One entry of an archive, decoded one segment at a time (the last one kept).
class NpkStream : public DataStream {
public:
    NpkStream(FILE* f, Bytes key, const uint8_t iv[16], NpkEntry e) : f_(f), key_(std::move(key)), e_(std::move(e)) {
        memcpy(iv_, iv, 16);
        int64_t at = 0;
        for (const NpkSegment& s : e_.segments) {
            starts_.push_back(at);
            at += s.size;
        }
    }
    ~NpkStream() override {
        if (f_) fclose(f_);
    }
    int64_t size() const override { return e_.size; }
    int64_t read_at(int64_t pos, uint8_t* dst, int64_t n) override {
        if (pos < 0 || n < 0) return -1;
        int64_t done = 0;
        while (done < n && pos < int64_t(e_.size)) {
            size_t i = size_t(std::upper_bound(starts_.begin(), starts_.end(), pos) - starts_.begin()) - 1;
            if (int(i) != cur_) {
                const NpkSegment& s = e_.segments[i];
                seg_.resize(s.size);
                if (!decode_segment(f_, key_, iv_, s, seg_.data(), tmp_, e_.name, nullptr)) {
                    cur_ = -1;
                    return done ? done : -1;
                }
                cur_ = int(i);
            }
            int64_t off = pos - starts_[i];
            int64_t k = std::min<int64_t>(n - done, int64_t(seg_.size()) - off);
            memcpy(dst + done, seg_.data() + off, size_t(k));
            done += k;
            pos += k;
        }
        return done;
    }

private:
    FILE* f_;
    Bytes key_;
    uint8_t iv_[16];
    NpkEntry e_;
    std::vector<int64_t> starts_;
    Bytes seg_, tmp_;
    int cur_ = -1;
};

}  // namespace

std::shared_ptr<DataStream> memory_stream(std::shared_ptr<const Bytes> data) {
    return std::make_shared<MemoryStream>(std::move(data));
}

bool NpkArchive::read(const NpkEntry& e, Bytes& out, std::string* error) {
    out.assign(e.size, 0);
    Bytes buf;
    size_t at = 0;
    for (const NpkSegment& s : e.segments) {
        if (at + s.size > out.size()) {
            set_error(error, e.name + ": size mismatch");
            return false;
        }
        if (!decode_segment(file_, key_, iv_, s, out.data() + at, buf, e.name, error)) return false;
        at += s.size;
    }
    if (at != e.size) {
        set_error(error, e.name + ": size mismatch");
        return false;
    }
    return true;
}

std::shared_ptr<DataStream> NpkArchive::open_stream(const NpkEntry& e) const {
    FILE* f = fopen(path_.c_str(), "rb");
    if (!f) return nullptr;
    return std::make_shared<NpkStream>(f, key_, iv_, e);
}

bool Vfs::mount(const std::string& path, std::string* error) {
    auto a = NpkArchive::open(path, keys_, error);
    if (!a) return false;
    archives_.push_back(std::move(a));
    return true;
}

bool Vfs::exists(const std::string& name) const {
    for (auto& a : archives_)
        if (a->find(name)) return true;
    return false;
}

bool Vfs::read(const std::string& name, Bytes& out, std::string* error) {
    for (auto it = archives_.rbegin(); it != archives_.rend(); ++it) {
        if (const NpkEntry* e = (*it)->find(name)) return (*it)->read(*e, out, error);
    }
    set_error(error, "not found: " + name);
    return false;
}

std::shared_ptr<DataStream> Vfs::open_stream(const std::string& name) const {
    for (auto it = archives_.rbegin(); it != archives_.rend(); ++it)
        if (const NpkEntry* e = (*it)->find(name)) return (*it)->open_stream(*e);
    return nullptr;
}

std::vector<Bytes> keys_from_executable(const Bytes& d) {
    std::vector<Bytes> out;
    std::map<std::pair<int, int32_t>, size_t> stores;  // (base, disp) -> offset of the imm32
    const size_t kGap = 32;
    size_t last = SIZE_MAX;
    const size_t n = d.size();
    auto s8 = [&](size_t p) { return int32_t(int8_t(d[p])); };
    auto s32 = [&](size_t p) { return int32_t(rd32(&d[p])); };
    for (size_t i = 0; i + 7 <= n;) {
        if (d[i] != 0xC7) {
            ++i;
            continue;
        }
        int base = -1;
        int32_t disp = 0;
        size_t size = 0;
        const uint8_t m = d[i + 1];
        if (m == 0x45) {
            base = 0, disp = s8(i + 2), size = 7;
        } else if (m == 0x85 && i + 10 <= n) {
            base = 0, disp = s32(i + 2), size = 10;
        } else if (m == 0x44 && d[i + 2] == 0x24 && i + 8 <= n) {
            base = 1, disp = s8(i + 3), size = 8;
        } else if (m == 0x84 && d[i + 2] == 0x24 && i + 11 <= n) {
            base = 1, disp = s32(i + 3), size = 11;
        }
        if (base < 0) {
            ++i;
            continue;
        }
        if (last != SIZE_MAX && i - last > kGap) stores.clear();
        stores[{base, disp}] = i + size - 4;
        last = i + size;
        for (int k = 0; k < 8; ++k) {
            const int32_t start = disp - 4 * k;
            Bytes key;
            for (int j = 0; j < 8; ++j) {
                auto it = stores.find({base, start + 4 * j});
                if (it == stores.end()) break;
                key.insert(key.end(), d.begin() + long(it->second), d.begin() + long(it->second) + 4);
            }
            if (key.size() == 32 && std::find(out.begin(), out.end(), key) == out.end()) out.push_back(key);
        }
        i += size;
    }
    return out;
}

size_t Vfs::find_keys(const std::string& dir, std::string* log) {
    namespace fs = std::filesystem;
    std::vector<fs::path> exes;
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(dir, ec)) {
        std::string ext = f.path().extension().string();
        for (char& c : ext) c = char(tolower(c));
        if (ext == ".exe" && f.is_regular_file(ec)) exes.push_back(f.path());
    }
    std::sort(exes.begin(), exes.end());
    for (const fs::path& p : exes) {
        FILE* f = fopen(p.string().c_str(), "rb");
        if (!f) continue;
        Bytes exe;
        uint8_t buf[65536];
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) exe.insert(exe.end(), buf, buf + r);
        fclose(f);
        size_t found = 0;
        for (Bytes& k : keys_from_executable(exe))
            if (std::find(keys_.begin(), keys_.end(), k) == keys_.end()) {
                keys_.push_back(std::move(k));
                ++found;
            }
        if (log) *log += p.filename().string() + ": " + std::to_string(found) + " candidate key(s)\n";
    }
    if (log && exes.empty()) *log += "no .exe in " + dir + "\n";
    return keys_.size();
}

}  // namespace diesel
