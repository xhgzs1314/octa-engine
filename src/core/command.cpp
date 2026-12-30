#include "core/command.h"
#include "core/log.h"

#include <cctype>
#include <cstdlib>

namespace octa {

bool CommandRegistry::tokenize(const char *line, std::vector<std::string> &out, std::string &err)
{
    out.clear();
    if (!line) {
        err = "null command line";
        return false;
    }
    std::size_t i = 0;
    const std::size_t n = std::char_traits<char>::length(line);
    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        if (i >= n) break;
        std::string token;
        if (line[i] == '"') {
            ++i;
            bool closed = false;
            while (i < n) {
                char c = line[i++];
                if (c == '\\') {
                    if (i >= n) {
                        err = "unterminated escape in quoted argument";
                        return false;
                    }
                    token.push_back(line[i++]);
                } else if (c == '"') {
                    closed = true;
                    break;
                } else {
                    token.push_back(c);
                }
            }
            if (!closed) {
                err = "unterminated quoted argument";
                return false;
            }
            if (i < n && !std::isspace(static_cast<unsigned char>(line[i]))) {
                err = "unexpected characters after quoted argument";
                return false;
            }
        } else {
            while (i < n && !std::isspace(static_cast<unsigned char>(line[i]))) {
                if (line[i] == '\\') {
                    ++i;
                    if (i >= n) {
                        err = "unterminated escape";
                        return false;
                    }
                }
                token.push_back(line[i++]);
            }
        }
        out.push_back(std::move(token));
    }
    if (out.empty()) {
        err = "empty command";
        return false;
    }
    return true;
}

const CommandRegistry::Command *CommandRegistry::find(const char *name) const
{
    if (!name) return nullptr;
    for (const auto &c : commands_) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

bool CommandRegistry::register_command(const char *name, const char *signature, Callback cb,
                                        void *user)
{
    if (!name || !*name || !signature || !cb) {
        log(LogLevel::Error, "command: invalid registration");
        return false;
    }
    for (std::size_t i = 0; i < std::char_traits<char>::length(signature); ++i) {
        char c = signature[i];
        if (c != 'i' && c != 'f' && c != 's' && c != 'b' && c != 'v') {
            log(LogLevel::Error, "command: '%s' has bad signature char '%c'", name, c);
            return false;
        }
        if (c == 'v' && i + 1 != std::char_traits<char>::length(signature)) {
            log(LogLevel::Error, "command: '%s' variadic 'v' must be last", name);
            return false;
        }
    }
    if (find(name)) {
        log(LogLevel::Error, "command: duplicate '%s'", name);
        return false;
    }
    commands_.push_back({name, signature, std::move(cb), user});
    return true;
}

bool CommandRegistry::exists(const char *name) const { return find(name) != nullptr; }

bool CommandRegistry::validate_signature(const Command &cmd,
                                          const std::vector<std::string> &args,
                                          std::string &err) const
{
    const std::size_t expected = args.size() - 1;
    const bool variadic = !cmd.signature.empty() && cmd.signature.back() == 'v';
    const std::size_t fixed = variadic ? cmd.signature.size() - 1 : cmd.signature.size();
    if (variadic ? (expected < fixed) : (expected != fixed)) {
        err = "command '" + cmd.name + "' expects " +
              (variadic ? "at least " : "") + std::to_string(fixed) + " argument(s), got " +
              std::to_string(expected);
        return false;
    }
    for (std::size_t i = 0; i < expected; ++i) {
        if (i >= fixed) break;
        const char c = cmd.signature[i];
        const std::string &s = args[i + 1];
        if (c == 's') continue;
        char *end = nullptr;
        if (c == 'i') {
            std::strtol(s.c_str(), &end, 10);
            if (!end || *end != '\0' || s.empty()) {
                err = "command '" + cmd.name + "' argument " + std::to_string(i + 1) +
                      " expects int, got '" + s + "'";
                return false;
            }
        } else if (c == 'f') {
            std::strtod(s.c_str(), &end);
            if (!end || *end != '\0' || s.empty()) {
                err = "command '" + cmd.name + "' argument " + std::to_string(i + 1) +
                      " expects float, got '" + s + "'";
                return false;
            }
        } else if (c == 'b') {
            if (s != "0" && s != "1" && s != "true" && s != "false" &&
                s != "on" && s != "off" && s != "yes" && s != "no") {
                err = "command '" + cmd.name + "' argument " + std::to_string(i + 1) +
                      " expects bool, got '" + s + "'";
                return false;
            }
        }
    }
    return true;
}

bool CommandRegistry::execute(const char *line, std::string &out)
{
    std::vector<std::string> args;
    std::string err;
    if (!tokenize(line, args, err)) {
        out = err;
        log(LogLevel::Error, "command: %s", err.c_str());
        return false;
    }
    const Command *cmd = find(args[0].c_str());
    if (!cmd) {
        err = "unknown command: " + args[0];
        out = err;
        log(LogLevel::Error, "command: %s", err.c_str());
        return false;
    }
    if (!validate_signature(*cmd, args, err)) {
        out = err;
        log(LogLevel::Error, "command: %s", err.c_str());
        return false;
    }
    return cmd->cb(args, cmd->user, out);
}

}  // namespace octa
