#pragma once

#include "core/types.h"

#include <functional>
#include <string>
#include <vector>

namespace octa {

// 参数签名：i=int, f=float, s=string, b=bool, v=可变剩余参数（仅可位于末尾，允许 0..N 个）
class CommandRegistry {
public:
    using Callback = std::function<bool(const std::vector<std::string> &args, void *user,
                                        std::string &out)>;

    bool register_command(const char *name, const char *signature, Callback cb,
                          void *user = nullptr);
    bool exists(const char *name) const;
    u32 count() const { return static_cast<u32>(commands_.size()); }

    static bool tokenize(const char *line, std::vector<std::string> &out, std::string &err);
    bool execute(const char *line, std::string &out);

private:
    struct Command {
        std::string name;
        std::string signature;
        Callback cb;
        void *user = nullptr;
    };

    const Command *find(const char *name) const;
    bool validate_signature(const Command &cmd, const std::vector<std::string> &args,
                            std::string &err) const;

    std::vector<Command> commands_;
};

}  // namespace octa
