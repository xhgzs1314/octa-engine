#pragma once

#include "core/types.h"

#include <string>

namespace octa::platform {

// 可执行文件完整路径；失败返回空串
std::string executable_path();
// 可执行文件所在目录（无尾部分隔符）；失败返回 "."
std::string executable_dir();
// 以系统分隔符拼接目录与文件名
std::string join_path(const std::string &dir, const std::string &name);
// 转为绝对路径；失败时原样返回
std::string absolute_path(const std::string &path);
// 默认资源根：<exe>/../assets（存在时）否则 <exe>/assets；返回绝对路径
std::string default_assets_dir();
// override_dir 非空转绝对路径，否则 default_assets_dir()
std::string resolve_assets_dir(const std::string &override_dir);
// 系统临时目录（无尾部分隔符）；失败返回 "."
std::string temp_dir();
// 生成进程内唯一的临时文件路径：<temp>\<prefix>_<pid>_<index><ext>
std::string temp_file_path(const char *prefix, u32 index, const char *ext);
// 删除文件（不存在视为成功）
bool remove_file(const std::string &path);
// 复制文件（覆盖目标；失败返回 false）
bool copy_file(const std::string &src, const std::string &dst);

}  // namespace octa::platform
