#include "resource/vfs.h"
#include "core/log.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <zlib.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace octa::resource {

namespace fs = std::filesystem;
namespace {

constexpr std::size_t kMaxDecompressedBytes = 64u * 1024u * 1024u;

u16 rd16(const u8 *p)
{
    return static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8);
}

u32 rd32(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool read_all_bytes(const std::string &path, std::vector<u8> &out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (sz > 0 && !f.read(reinterpret_cast<char *>(out.data()), sz)) return false;
    return true;
}

bool inflate_stream(const u8 *data, std::size_t size, std::vector<u8> &out, int window_bits)
{
    out.clear();
    if (!data || size == 0) return false;
    z_stream strm{};
    if (inflateInit2(&strm, window_bits) != Z_OK) return false;
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(data));
    strm.avail_in = static_cast<uInt>(std::min<std::size_t>(size, 0xFFFFFFFFu));
    u8 chunk[16384];
    bool ok = true;
    for (;;) {
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        const int ret = inflate(&strm, Z_NO_FLUSH);
        const std::size_t produced = sizeof(chunk) - strm.avail_out;
        if (produced > kMaxDecompressedBytes - out.size()) {
            ok = false;
            break;
        }
        out.insert(out.end(), chunk, chunk + produced);
        if (ret == Z_STREAM_END) break;
        if (ret != Z_OK) {
            ok = false;
            break;
        }
        if (strm.avail_in == 0 && produced == 0) {
            ok = false;
            break;
        }
    }
    inflateEnd(&strm);
    if (!ok) out.clear();
    return ok;
}

}  // namespace

bool inflate_zlib(const u8 *data, std::size_t size, std::vector<u8> &out)
{
    return inflate_stream(data, size, out, MAX_WBITS);
}

bool inflate_gzip(const u8 *data, std::size_t size, std::vector<u8> &out)
{
    out.clear();
    if (!data || size < 18 || data[0] != 0x1F || data[1] != 0x8B || data[2] != 8) return false;
    const u8 flg = data[3];
    std::size_t pos = 10;
    if (flg & 0x04) {  // FEXTRA
        if (pos + 2 > size) return false;
        const std::size_t xlen = rd16(data + pos);
        pos += 2 + xlen;
        if (pos > size) return false;
    }
    if (flg & 0x08) {  // FNAME
        while (pos < size && data[pos] != 0) ++pos;
        ++pos;
        if (pos > size) return false;
    }
    if (flg & 0x10) {  // FCOMMENT
        while (pos < size && data[pos] != 0) ++pos;
        ++pos;
        if (pos > size) return false;
    }
    if (flg & 0x02) pos += 2;  // FHCRC
    if (pos + 8 > size) return false;
    const std::size_t payload = size - pos - 8;
    if (!inflate_stream(data + pos, payload, out, -MAX_WBITS)) return false;
    const u32 expected_crc = rd32(data + size - 8);
    const u32 expected_size = rd32(data + size - 4);
    if (crc32_bytes(out.data(), out.size()) != expected_crc ||
        static_cast<u32>(out.size()) != expected_size) {
        log(LogLevel::Error, "vfs: gzip CRC/size mismatch");
        out.clear();
        return false;
    }
    return true;
}

u32 crc32_bytes(const u8 *data, std::size_t size, u32 seed)
{
    return static_cast<u32>(::crc32(seed, reinterpret_cast<const Bytef *>(data),
                                   static_cast<uInt>(size)));
}

std::string normalize_virtual_path(const std::string &path)
{
    std::string s = path;
    for (char &c : s) {
        if (c == '\\') c = '/';
    }
    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == '/') ++i;
        std::size_t start = i;
        while (i < s.size() && s[i] != '/') ++i;
        if (i == start) break;
        const std::string part = s.substr(start, i - start);
        if (part == ".") continue;
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
            continue;
        }
        parts.push_back(part);
    }
    std::string out;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k) out.push_back('/');
        out += parts[k];
    }
    return out;
}

struct Vfs::Impl {
    enum class Kind { Dir, Zip, Gz };
    struct ZipEntry {
        std::string name;
        u16 method = 0;
        u32 crc = 0;
        u32 comp_size = 0;
        u32 uncomp_size = 0;
        u32 local_offset = 0;
    };
    struct Mount {
        Kind kind = Kind::Dir;
        std::string path;   // 目录或包文件路径
        std::string virtual_name;  // gz 虚拟文件名
        std::vector<u8> package_bytes;
        std::vector<ZipEntry> zip_entries;
    };

    std::vector<Mount> mounts;

    bool load_zip(const std::string &zip_path, Mount &mount)
    {
        std::vector<u8> bytes;
        if (!read_all_bytes(zip_path, bytes) || bytes.size() < 22) {
            log(LogLevel::Error, "vfs: failed to read zip '%s'", zip_path.c_str());
            return false;
        }
        std::size_t eocd = std::string::npos;
        const std::size_t min_pos = bytes.size() >= 65557 ? bytes.size() - 65557 : 0;
        for (std::size_t p = bytes.size() - 22;; --p) {
            if (rd32(bytes.data() + p) == 0x06054b50u) {
                eocd = p;
                break;
            }
            if (p == min_pos) break;
        }
        if (eocd == std::string::npos) {
            log(LogLevel::Error, "vfs: zip EOCD not found '%s'", zip_path.c_str());
            return false;
        }
        const u16 entries = rd16(bytes.data() + eocd + 10);
        const u32 cd_size = rd32(bytes.data() + eocd + 12);
        const u32 cd_offset = rd32(bytes.data() + eocd + 16);
        if (static_cast<u64>(cd_offset) + cd_size > bytes.size()) {
            log(LogLevel::Error, "vfs: zip central directory out of bounds '%s'",
                zip_path.c_str());
            return false;
        }
        std::size_t p = cd_offset;
        for (u16 i = 0; i < entries; ++i) {
            if (p + 46 > bytes.size() || rd32(bytes.data() + p) != 0x02014b50u) {
                log(LogLevel::Error, "vfs: zip central header invalid at entry %u '%s'",
                    static_cast<unsigned>(i), zip_path.c_str());
                return false;
            }
            const u8 *h = bytes.data() + p;
            ZipEntry e;
            e.method = rd16(h + 10);
            e.crc = rd32(h + 16);
            e.comp_size = rd32(h + 20);
            e.uncomp_size = rd32(h + 24);
            const u16 name_len = rd16(h + 28);
            const u16 extra_len = rd16(h + 30);
            const u16 comment_len = rd16(h + 32);
            e.local_offset = rd32(h + 42);
            if (p + 46 + name_len > bytes.size()) return false;
            e.name = normalize_virtual_path(
                std::string(reinterpret_cast<const char *>(h + 46), name_len));
            if (e.method == 0 || e.method == 8) {
                if (!e.name.empty()) mount.zip_entries.push_back(std::move(e));
            }
            p += 46 + name_len + extra_len + comment_len;
            if (p > bytes.size()) return false;
        }
        mount.package_bytes = std::move(bytes);
        return true;
    }

    bool read_zip_entry(const Mount &m, const ZipEntry &e, std::vector<u8> &out) const
    {
        const std::vector<u8> &bytes = m.package_bytes;
        if (static_cast<u64>(e.local_offset) + 30 > bytes.size()) return false;
        const u8 *lh = bytes.data() + e.local_offset;
        if (rd32(lh) != 0x04034b50u) return false;
        const u16 name_len = rd16(lh + 26);
        const u16 extra_len = rd16(lh + 28);
        const u64 data_off = static_cast<u64>(e.local_offset) + 30 + name_len + extra_len;
        if (data_off + e.comp_size > bytes.size()) return false;
        const u8 *comp = bytes.data() + data_off;
        if (e.method == 0) {
            if (e.comp_size != e.uncomp_size) return false;
            out.assign(comp, comp + e.comp_size);
        } else if (e.method == 8) {
            if (!inflate_zlib(comp, e.comp_size, out)) return false;
            if (out.size() != e.uncomp_size) return false;
        } else {
            return false;
        }
        if (crc32_bytes(out.data(), out.size()) != e.crc) {
            log(LogLevel::Error, "vfs: zip CRC mismatch for '%s'", e.name.c_str());
            out.clear();
            return false;
        }
        return true;
    }

    bool resolve_writable(const std::string &vpath, fs::path &full) const
    {
        for (const auto &m : mounts) {
            if (m.kind != Kind::Dir) continue;
            std::error_code ec;
            const fs::path candidate = fs::path(m.path) / fs::path(vpath);
            const std::string canon = fs::weakly_canonical(candidate, ec).string();
            if (ec || canon.compare(0, m.path.size(), m.path) != 0 ||
                (canon.size() != m.path.size() && canon[m.path.size()] != '\\' &&
                 canon[m.path.size()] != '/')) continue;
            full = candidate;
            return true;
        }
        return false;
    }
};

Vfs::Vfs() : impl_(new Impl()) {}

Vfs::~Vfs()
{
    delete impl_;
    impl_ = nullptr;
}

bool Vfs::add_dir(const std::string &dir)
{
    if (dir.empty()) return false;
    std::error_code ec;
    const fs::path p(dir);
    if (!fs::exists(p, ec) || !fs::is_directory(p, ec)) {
        log(LogLevel::Error, "vfs: directory not found '%s'", dir.c_str());
        return false;
    }
    Impl::Mount m;
    m.kind = Impl::Kind::Dir;
    m.path = fs::weakly_canonical(p, ec).string();
    impl_->mounts.push_back(std::move(m));
    return true;
}

bool Vfs::add_zip(const std::string &zip_path)
{
    Impl::Mount m;
    m.kind = Impl::Kind::Zip;
    m.path = zip_path;
    if (!impl_->load_zip(zip_path, m)) return false;
    log(LogLevel::Info, "vfs: mounted zip '%s' (%zu entries)", zip_path.c_str(),
        m.zip_entries.size());
    impl_->mounts.push_back(std::move(m));
    return true;
}

bool Vfs::add_gz(const std::string &gz_path, const std::string &virtual_name)
{
    const std::string vname = normalize_virtual_path(virtual_name);
    if (vname.empty()) return false;
    Impl::Mount m;
    m.kind = Impl::Kind::Gz;
    m.path = gz_path;
    m.virtual_name = vname;
    std::vector<u8> compressed;
    if (!read_all_bytes(gz_path, compressed) || !inflate_gzip(compressed.data(),
                                                              compressed.size(),
                                                              m.package_bytes)) {
        log(LogLevel::Error, "vfs: failed to load gzip '%s'", gz_path.c_str());
        return false;
    }
    log(LogLevel::Info, "vfs: mounted gzip '%s' as '%s' (%zu bytes)", gz_path.c_str(),
        vname.c_str(), m.package_bytes.size());
    impl_->mounts.push_back(std::move(m));
    return true;
}

void Vfs::clear() { impl_->mounts.clear(); }
u32 Vfs::mount_count() const { return static_cast<u32>(impl_->mounts.size()); }

bool Vfs::exists(const std::string &virtual_path) const
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    if (vpath.empty()) return false;
    for (const auto &m : impl_->mounts) {
        if (m.kind == Impl::Kind::Dir) {
            std::error_code ec;
            const fs::path full = fs::path(m.path) / fs::path(vpath);
            const std::string canon = fs::weakly_canonical(full, ec).string();
            if (!ec && canon.compare(0, m.path.size(), m.path) == 0 &&
                (canon.size() == m.path.size() || canon[m.path.size()] == '\\' ||
                 canon[m.path.size()] == '/') &&
                fs::is_regular_file(full, ec)) {
                return true;
            }
        } else if (m.kind == Impl::Kind::Zip) {
            for (const auto &e : m.zip_entries) {
                if (e.name == vpath) return true;
            }
        } else if (m.kind == Impl::Kind::Gz) {
            if (m.virtual_name == vpath) return true;
        }
    }
    return false;
}

bool Vfs::resolve(const std::string &virtual_path, std::string &resolved) const
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    resolved.clear();
    if (vpath.empty()) return false;
    for (const auto &m : impl_->mounts) {
        if (m.kind == Impl::Kind::Dir) {
            std::error_code ec;
            const fs::path full = fs::path(m.path) / fs::path(vpath);
            const std::string canon = fs::weakly_canonical(full, ec).string();
            if (ec || canon.compare(0, m.path.size(), m.path) != 0 ||
                (canon.size() != m.path.size() && canon[m.path.size()] != '\\' &&
                 canon[m.path.size()] != '/') ||
                !fs::is_regular_file(full, ec)) {
                continue;
            }
            resolved = full.string();
            return true;
        } else if (m.kind == Impl::Kind::Zip) {
            for (const auto &e : m.zip_entries) {
                if (e.name == vpath) {
                    resolved = m.path + "!" + e.name;
                    return true;
                }
            }
        } else if (m.kind == Impl::Kind::Gz) {
            if (m.virtual_name == vpath) {
                resolved = m.path + "!" + vpath;
                return true;
            }
        }
    }
    return false;
}

bool Vfs::read_file(const std::string &virtual_path, std::vector<u8> &out,
                    std::string *resolved) const
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    out.clear();
    if (vpath.empty()) return false;
    for (const auto &m : impl_->mounts) {
        if (m.kind == Impl::Kind::Dir) {
            std::error_code ec;
            const fs::path full = fs::path(m.path) / fs::path(vpath);
            const std::string canon = fs::weakly_canonical(full, ec).string();
            if (ec || canon.compare(0, m.path.size(), m.path) != 0 ||
                (canon.size() != m.path.size() && canon[m.path.size()] != '\\' &&
                 canon[m.path.size()] != '/') ||
                !fs::is_regular_file(full, ec)) {
                continue;
            }
            if (read_all_bytes(full.string(), out)) {
                if (resolved) *resolved = full.string();
                return true;
            }
        } else if (m.kind == Impl::Kind::Zip) {
            for (const auto &e : m.zip_entries) {
                if (e.name == vpath) {
                    if (impl_->read_zip_entry(m, e, out)) {
                        if (resolved) *resolved = m.path + "!" + e.name;
                        return true;
                    }
                    return false;
                }
            }
        } else if (m.kind == Impl::Kind::Gz) {
            if (m.virtual_name == vpath) {
                out = m.package_bytes;
                if (resolved) *resolved = m.path + "!" + vpath;
                return true;
            }
        }
    }
    log(LogLevel::Warn, "vfs: file not found '%s'", vpath.c_str());
    return false;
}

bool Vfs::write_file(const std::string &virtual_path, const std::vector<u8> &data,
                     std::string *resolved)
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    fs::path full;
    if (vpath.empty() || !impl_->resolve_writable(vpath, full)) {
        log(LogLevel::Error, "vfs: no writable mount for '%s'", vpath.c_str());
        return false;
    }
    std::error_code ec;
    fs::create_directories(full.parent_path(), ec);
    std::ofstream out(full, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char *>(data.data()),
              static_cast<std::streamsize>(data.size()));
    out.flush();
    if (!out) return false;
    if (resolved) *resolved = full.string();
    return true;
}

bool Vfs::remove_file(const std::string &virtual_path)
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    fs::path full;
    if (vpath.empty() || !impl_->resolve_writable(vpath, full)) return false;
    std::error_code ec;
    return fs::is_regular_file(full, ec) && fs::remove(full, ec) && !ec;
}

bool Vfs::rename_file(const std::string &from, const std::string &to)
{
    const std::string src = normalize_virtual_path(from);
    const std::string dst = normalize_virtual_path(to);
    fs::path src_full, dst_full;
    if (src.empty() || dst.empty() || !impl_->resolve_writable(src, src_full) ||
        !impl_->resolve_writable(dst, dst_full)) return false;
#ifdef _WIN32
    return ::MoveFileExW(src_full.c_str(), dst_full.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::error_code ec;
    fs::rename(src_full, dst_full, ec);
    return !ec;
#endif
}

bool Vfs::writable_path(const std::string &virtual_path, std::string *resolved) const
{
    const std::string vpath = normalize_virtual_path(virtual_path);
    fs::path full;
    if (vpath.empty() || !impl_->resolve_writable(vpath, full)) return false;
    if (resolved) *resolved = full.string();
    return true;
}

std::vector<std::string> Vfs::list_files(const std::string &prefix) const
{
    const std::string pfx = normalize_virtual_path(prefix);
    std::set<std::string> all;
    for (const auto &m : impl_->mounts) {
        if (m.kind == Impl::Kind::Dir) {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(m.path, ec), end; it != end; it.increment(ec)) {
                if (ec || !it->is_regular_file(ec)) continue;
                const std::string rel = fs::relative(it->path(), m.path, ec).generic_string();
                if (!ec && !rel.empty()) all.insert(normalize_virtual_path(rel));
            }
        } else if (m.kind == Impl::Kind::Zip) {
            for (const auto &e : m.zip_entries) all.insert(e.name);
        } else if (m.kind == Impl::Kind::Gz) {
            all.insert(m.virtual_name);
        }
    }
    std::vector<std::string> out;
    for (const auto &name : all) {
        if (pfx.empty() || name.compare(0, pfx.size(), pfx) == 0) out.push_back(name);
    }
    return out;
}

}  // namespace octa::resource
