#pragma once

#include <string>

namespace octa::platform {

// 可执行文件所在目录（无尾部分隔符）；失败返回 "."
std::string executable_dir();
// 以系统分隔符拼接目录与文件名
std::string join_path(const std::string &dir, const std::string &name);
// 转为绝对路径；失败时原样返回
std::string absolute_path(const std::string &path);

}  // namespace octa::platform
