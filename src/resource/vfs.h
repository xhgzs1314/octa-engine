#pragma once

#include "core/types.h"

#include <string>
#include <vector>

namespace octa::resource {

// zlib/gzip 解压与 CRC32 工具（供 VFS 资源包与验证共用）
bool inflate_zlib(const u8 *data, std::size_t size, std::vector<u8> &out);
bool inflate_gzip(const u8 *data, std::size_t size, std::vector<u8> &out);
u32 crc32_bytes(const u8 *data, std::size_t size, u32 seed = 0);
std::string normalize_virtual_path(const std::string &path);

// 有序挂载虚拟文件系统：目录、zip 包、gzip 单文件；按挂载顺序解析优先级，
// 目录可写（取首个可写挂载点），包只读。支持 zip/gzip 需要 -lz。
class Vfs {
public:
    Vfs();
    ~Vfs();
    Vfs(const Vfs &) = delete;
    Vfs &operator=(const Vfs &) = delete;

    bool add_dir(const std::string &dir);
    bool add_zip(const std::string &zip_path);
    bool add_gz(const std::string &gz_path, const std::string &virtual_name);
    void clear();

    bool exists(const std::string &virtual_path) const;
    // 仅解析命中的挂载信息（不读取内容）；resolved 输出实际命中的挂载路径+虚拟路径
    bool resolve(const std::string &virtual_path, std::string &resolved) const;
    // 返回解压后的文件内容；resolved 输出实际命中的挂载路径+虚拟路径
    bool read_file(const std::string &virtual_path, std::vector<u8> &out,
                   std::string *resolved = nullptr) const;
    bool write_file(const std::string &virtual_path, const std::vector<u8> &data,
                    std::string *resolved = nullptr);
    bool remove_file(const std::string &virtual_path);
    bool rename_file(const std::string &from, const std::string &to);
    // 首个可写目录挂载点的实际磁盘路径（供外部文件锁使用）
    bool writable_path(const std::string &virtual_path, std::string *resolved = nullptr) const;
    // 汇总所有挂载点的虚拟文件（去重、排序）
    std::vector<std::string> list_files(const std::string &prefix = "") const;
    u32 mount_count() const;

private:
    struct Impl;
    Impl *impl_;
};

}  // namespace octa::resource
