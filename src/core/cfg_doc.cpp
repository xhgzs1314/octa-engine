#include "core/cfg_doc.h"
#include "core/log.h"
#include "platform/filesystem.h"
#include "platform/paths.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace octa {

namespace {

void merge_values(CfgValue &dst, const CfgValue &src, bool from_include);
void mark_included(CfgValue &v);

bool valid_name_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-';
}

bool valid_name(const std::string &s)
{
    if (s.empty() || s.front() == '.' || s.back() == '.') return false;
    for (char c : s) {
        if (!valid_name_char(c)) return false;
        if (c == '.' && s.find("..") != std::string::npos) return false;
    }
    return true;
}

std::string trim(const std::string &s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string dir_of(const std::string &path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string fmt_float(f64 v)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
}

std::string quote_escape(const std::string &s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

struct Cursor {
    const std::string &text;
    std::size_t pos = 0;
    u32 line = 1;
    u32 col = 1;

    explicit Cursor(const std::string &t) : text(t) {}

    bool eof() const { return pos >= text.size(); }
    char peek(std::size_t off = 0) const
    {
        return pos + off < text.size() ? text[pos + off] : '\0';
    }
    void advance()
    {
        if (pos >= text.size()) return;
        if (text[pos] == '\n') { ++line; col = 1; }
        else ++col;
        ++pos;
    }
    void skip_inline_ws()
    {
        while (!eof() && (peek() == ' ' || peek() == '\t' || peek() == '\r')) advance();
    }
    bool at_line_comment() const
    {
        return peek() == '#' || (peek() == '/' && peek(1) == '/');
    }
    void skip_ws_comments()
    {
        for (;;) {
            skip_inline_ws();
            if (eof()) return;
            if (peek() == '\n') { advance(); continue; }
            if (at_line_comment()) {
                while (!eof() && peek() != '\n') advance();
                continue;
            }
            return;
        }
    }
    void skip_to_eol()
    {
        while (!eof() && peek() != '\n') advance();
        if (!eof()) advance();
    }
    bool eol_or_comment()
    {
        skip_inline_ws();
        return eof() || peek() == '\n' || at_line_comment();
    }
};

struct Parser {
    CfgDoc &doc;
    CfgParseOptions opt;
    u32 include_depth = 0;
    std::vector<std::string> include_stack;
    CfgValue *current_table = nullptr;
    CfgValue *current_array_elem = nullptr;

    Parser(CfgDoc &d, const CfgParseOptions &o, u32 depth, std::vector<std::string> stack)
        : doc(d), opt(o), include_depth(depth), include_stack(std::move(stack)),
          current_table(&doc.root())
    {}

    void diag(Cursor &c, const std::string &msg) { doc.add_diag(c.line, c.col, msg); }

    bool parse_string(Cursor &c, std::string &out)
    {
        const char quote = c.peek();
        c.advance();
        out.clear();
        while (!c.eof()) {
            char ch = c.peek();
            if (ch == '\n') { diag(c, "unterminated string"); return false; }
            if (ch == quote) { c.advance(); return true; }
            if (quote == '"' && ch == '\\') {
                c.advance();
                if (c.eof()) { diag(c, "unterminated escape"); return false; }
                char e = c.peek();
                c.advance();
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 'n': out.push_back('\n'); break;
                    case 't': out.push_back('\t'); break;
                    case 'r': out.push_back('\r'); break;
                    case '0': out.push_back('\0'); break;
                    default: diag(c, "unknown escape"); return false;
                }
            } else {
                out.push_back(ch);
                c.advance();
            }
        }
        diag(c, "unterminated string");
        return false;
    }

    bool parse_bare(Cursor &c, std::string &out)
    {
        out.clear();
        while (!c.eof()) {
            char ch = c.peek();
            if (std::isspace(static_cast<unsigned char>(ch)) || ch == ',' || ch == ']' ||
                ch == '}' || ch == '#' || (ch == '/' && c.peek(1) == '/')) break;
            out.push_back(ch);
            c.advance();
        }
        return !out.empty();
    }

    CfgValue parse_scalar_token(const std::string &tok)
    {
        std::string lower = tok;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lower == "true" || lower == "yes" || lower == "on") return CfgValue::make_bool(true);
        if (lower == "false" || lower == "no" || lower == "off") return CfgValue::make_bool(false);
        if (tok.size() > 1 && tok[0] == '#') {
            const std::string hex = tok.substr(1);
            if ((hex.size() == 3 || hex.size() == 6 || hex.size() == 8) &&
                std::all_of(hex.begin(), hex.end(), [](unsigned char ch) {
                    return std::isxdigit(ch) != 0;
                })) {
                return CfgValue::make_string(tok);
            }
        }
        char *end = nullptr;
        if (tok.size() > 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
            const long long v = std::strtoll(tok.c_str() + 2, &end, 16);
            if (end && *end == '\0') return CfgValue::make_int(static_cast<i64>(v));
        } else {
            const long long iv = std::strtoll(tok.c_str(), &end, 10);
            if (end && *end == '\0' && tok[0] != '+' && tok[0] != '-' &&
                tok.find('.') == std::string::npos &&
                tok.find('e') == std::string::npos &&
                tok.find('E') == std::string::npos) {
                return CfgValue::make_int(static_cast<i64>(iv));
            }
            const f64 fv = std::strtod(tok.c_str(), &end);
            if (end && *end == '\0' && std::isfinite(fv)) return CfgValue::make_float(fv);
        }
        return CfgValue::make_string(tok);
    }

    bool parse_value(Cursor &c, u32 depth, CfgValue &out)
    {
        if (depth > opt.max_depth) { diag(c, "nesting depth exceeded"); return false; }
        c.skip_ws_comments();
        if (c.eof()) { diag(c, "missing value"); return false; }
        const char ch = c.peek();
        if (ch == '"' || ch == '\'') {
            std::string s;
            if (!parse_string(c, s)) return false;
            out = CfgValue::make_string(std::move(s));
            return true;
        }
        if (ch == '[') {
            c.advance();
            out = CfgValue::make_array();
            for (;;) {
                c.skip_ws_comments();
                if (c.eof()) { diag(c, "unterminated array"); return false; }
                if (c.peek() == ']') { c.advance(); return true; }
                CfgValue elem;
                if (!parse_value(c, depth + 1, elem)) return false;
                out.arr.push_back(std::move(elem));
                c.skip_ws_comments();
                if (c.peek() == ',') { c.advance(); continue; }
                if (c.peek() == ']') { c.advance(); return true; }
                diag(c, "expected ',' or ']' in array");
                return false;
            }
        }
        if (ch == '{') {
            c.advance();
            out = CfgValue::make_table();
            for (;;) {
                c.skip_ws_comments();
                if (c.eof()) { diag(c, "unterminated inline table"); return false; }
                if (c.peek() == '}') { c.advance(); return true; }
                std::string key;
                if (!parse_bare(c, key) || !valid_name(key)) {
                    diag(c, "invalid inline table key");
                    return false;
                }
                c.skip_inline_ws();
                if (c.peek() != '=') { diag(c, "expected '=' in inline table"); return false; }
                c.advance();
                CfgValue val;
                if (!parse_value(c, depth + 1, val)) return false;
                out.set(key, std::move(val));
                c.skip_ws_comments();
                if (c.peek() == ',') { c.advance(); continue; }
                if (c.peek() == '}') { c.advance(); return true; }
                diag(c, "expected ',' or '}' in inline table");
                return false;
            }
        }
        std::string tok;
        if (!parse_bare(c, tok)) { diag(c, "expected value"); return false; }
        std::string lower = tok;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lower == "nan" || lower == "inf" || lower == "+inf" || lower == "-inf") {
            diag(c, "non-finite numeric literal");
            return false;
        }
        out = parse_scalar_token(tok);
        return true;
    }

    CfgValue *ensure_path(CfgValue &base, const std::string &path)
    {
        CfgValue *cur = &base;
        std::size_t start = 0;
        while (start <= path.size()) {
            const std::size_t dot = path.find('.', start);
            const std::string part = path.substr(start, dot == std::string::npos
                ? std::string::npos : dot - start);
            if (part.empty()) return nullptr;
            CfgValue *found = cur->find(part);
            if (!found) {
                cur->table.emplace_back(part, CfgValue::make_table());
                found = &cur->table.back().second;
            }
            if (found->type != CfgValue::Type::Table) return nullptr;
            cur = found;
            if (dot == std::string::npos) break;
            start = dot + 1;
        }
        return cur;
    }

    bool assign(Cursor &c, CfgValue &table, const std::string &key, CfgValue val)
    {
        CfgValue *target = &table;
        std::string leaf = key;
        const std::size_t dot = key.rfind('.');
        if (dot != std::string::npos) {
            target = ensure_path(table, key.substr(0, dot));
            if (!target || target->type != CfgValue::Type::Table) {
                diag(c, "dotted key path conflict: " + key);
                return false;
            }
            leaf = key.substr(dot + 1);
        }
        CfgValue *found = target->find(leaf);
        if (found && found->_local) {
            diag(c, "duplicate key '" + key + "'");
            return false;
        }
        val._local = true;
        if (found) {
            *found = std::move(val);
        } else {
            target->table.emplace_back(leaf, std::move(val));
        }
        return true;
    }

    bool parse_header(Cursor &c, bool array_table)
    {
        c.advance();  // first '['
        if (array_table) c.advance();  // second '['
        c.skip_inline_ws();
        std::string name;
        while (!c.eof()) {
            char ch = c.peek();
            if (ch == ']') break;
            if (!valid_name_char(ch)) { diag(c, "invalid header character"); return false; }
            name.push_back(ch);
            c.advance();
        }
        if (!valid_name(name)) { diag(c, "invalid header name"); return false; }
        c.advance();  // ']'
        if (array_table) {
            if (c.peek() != ']') { diag(c, "expected ']]'"); return false; }
            c.advance();
        }
        if (!c.eol_or_comment()) { diag(c, "unexpected trailing characters in header"); return false; }
        if (array_table) {
            CfgValue *owner = nullptr;
            std::string arr_key = name;
            const std::size_t dot = name.rfind('.');
            if (dot != std::string::npos) {
                owner = ensure_path(doc.root(), name.substr(0, dot));
                arr_key = name.substr(dot + 1);
            } else owner = &doc.root();
            if (!owner || owner->type != CfgValue::Type::Table) {
                diag(c, "header path conflict: " + name);
                return false;
            }
            CfgValue *arr = owner->find(arr_key);
            if (!arr) {
                owner->table.emplace_back(arr_key, CfgValue::make_array());
                arr = &owner->table.back().second;
            }
            if (arr->type != CfgValue::Type::Array) {
                diag(c, "header conflicts with existing key: " + name);
                return false;
            }
            arr->arr.push_back(CfgValue::make_table());
            current_array_elem = &arr->arr.back();
            current_table = current_array_elem;
        } else {
            CfgValue *t = ensure_path(doc.root(), name);
            if (!t || t->type != CfgValue::Type::Table) {
                diag(c, "header path conflict: " + name);
                return false;
            }
            current_table = t;
            current_array_elem = nullptr;
        }
        return true;
    }

    bool parse_include(Cursor &c)
    {
        std::string directive;
        parse_bare(c, directive);
        if (directive != "@include") { diag(c, "unknown directive"); return false; }
        c.skip_inline_ws();
        std::string rel;
        if (c.peek() == '"' || c.peek() == '\'') {
            if (!parse_string(c, rel)) return false;
        } else if (!parse_bare(c, rel)) {
            diag(c, "@include requires a path");
            return false;
        }
        if (!c.eol_or_comment()) { diag(c, "unexpected trailing characters in @include"); return false; }
        if (!opt.allow_includes) return true;
        if (include_depth >= opt.max_include_depth) {
            diag(c, "include depth exceeded");
            return false;
        }
        const std::string base_dir = doc.source_path().empty()
            ? std::string() : dir_of(doc.source_path());
        const std::string full = rel.empty() ? rel
            : (base_dir.empty() ? platform::absolute_path(rel)
                                : platform::absolute_path(platform::join_path(base_dir, rel)));
        const std::string norm = platform::normalize_path(full);
        if (std::find(include_stack.begin(), include_stack.end(), norm) != include_stack.end()) {
            diag(c, "circular include: " + norm);
            return false;
        }
        std::ifstream in(norm, std::ios::binary);
        if (!in) { diag(c, "cannot open include: " + norm); return false; }
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        CfgDoc sub;
        std::vector<std::string> stack = include_stack;
        stack.push_back(norm);
        if (!sub.parse_impl(text, norm, opt, include_depth + 1, stack)) {
            for (const auto &d : sub.diags()) doc.add_diag(d.line, d.column, "included " + d.message);
            return false;
        }
        doc.add_include(norm);
        merge_values(doc.root(), sub.root(), true);
        return true;
    }

    bool run(const std::string &text)
    {
        Cursor c(text);
        u32 lines = 0;
        while (!c.eof()) {
            c.skip_ws_comments();
            if (c.eof()) break;
            if (++lines > opt.max_lines) { diag(c, "line limit exceeded"); return false; }
            const u32 line = c.line;
            const u32 col = c.col;
            if (c.peek() == '[') {
                if (!parse_header(c, c.peek(1) == '[')) return false;
                continue;
            }
            if (c.peek() == '@') {
                if (!parse_include(c)) return false;
                continue;
            }
            std::string key;
            while (!c.eof() && valid_name_char(c.peek())) {
                key.push_back(c.peek());
                c.advance();
            }
            if (!valid_name(key)) {
                doc.add_diag(line, col, "invalid key");
                return false;
            }
            c.skip_inline_ws();
            CfgValue val;
            if (c.peek() == '=') {
                c.advance();
                if (!parse_value(c, 0, val)) return false;
            } else if (opt.allow_legacy_space && !c.eol_or_comment() && c.peek() != '\n') {
                const u32 vline = c.line, vcol = c.col;
                std::string rest;
                while (!c.eof() && c.peek() != '\n') {
                    if (c.at_line_comment()) break;
                    rest.push_back(c.peek());
                    c.advance();
                }
                rest = trim(rest);
                Cursor vc(rest);
                if (rest.size() >= 2 && (rest.front() == '"' || rest.front() == '\'')) {
                    std::string s;
                    if (!parse_string(vc, s)) {
                        doc.add_diag(vline, vcol, "unterminated quoted value");
                        return false;
                    }
                    if (!vc.eol_or_comment()) {
                        doc.add_diag(vline, vcol, "unexpected trailing characters in legacy value");
                        return false;
                    }
                    val = CfgValue::make_string(std::move(s));
                } else {
                    val = parse_scalar_token(rest);
                }
            } else {
                doc.add_diag(line, col, "expected '=' after key");
                return false;
            }
            CfgValue *target = current_table ? current_table : &doc.root();
            if (!assign(c, *target, key, std::move(val))) return false;
            if (!c.eol_or_comment()) {
                diag(c, "unexpected trailing characters");
                return false;
            }
        }
        return doc.diags().empty();
    }
};

void write_value(std::string &out, const CfgValue &v)
{
    switch (v.type) {
        case CfgValue::Type::Bool: out += v.b ? "true" : "false"; break;
        case CfgValue::Type::Int: out += std::to_string(v.i); break;
        case CfgValue::Type::Float: out += fmt_float(v.f); break;
        case CfgValue::Type::String: out += quote_escape(v.s); break;
        case CfgValue::Type::Array: {
            out.push_back('[');
            for (std::size_t i = 0; i < v.arr.size(); ++i) {
                if (i) out += ", ";
                write_value(out, v.arr[i]);
            }
            out.push_back(']');
            break;
        }
        case CfgValue::Type::Table: {
            out.push_back('{');
            for (std::size_t i = 0; i < v.table.size(); ++i) {
                if (i) out += ", ";
                out += v.table[i].first;
                out += " = ";
                write_value(out, v.table[i].second);
            }
            out.push_back('}');
            break;
        }
        case CfgValue::Type::Null: out += "null"; break;
    }
}

bool all_tables(const CfgValue &v)
{
    if (v.type != CfgValue::Type::Array || v.arr.empty()) return false;
    for (const auto &e : v.arr) if (e.type != CfgValue::Type::Table) return false;
    return true;
}

void write_table(std::string &out, const std::string &prefix, const CfgValue &table,
                 bool inline_children = false)
{
    for (const auto &kv : table.table) {
        if (inline_children && (kv.second.type == CfgValue::Type::Table ||
                                all_tables(kv.second))) {
            out += kv.first;
            out += " = ";
            write_value(out, kv.second);
            out.push_back('\n');
            continue;
        }
        if (kv.second.type == CfgValue::Type::Table || all_tables(kv.second)) continue;
        out += kv.first;
        out += " = ";
        write_value(out, kv.second);
        out.push_back('\n');
    }
    if (inline_children) return;
    for (const auto &kv : table.table) {
        if (kv.second.type != CfgValue::Type::Table) continue;
        const std::string path = prefix.empty() ? kv.first : prefix + "." + kv.first;
        out += "\n[" + path + "]\n";
        write_table(out, path, kv.second);
    }
    for (const auto &kv : table.table) {
        if (!all_tables(kv.second)) continue;
        const std::string path = prefix.empty() ? kv.first : prefix + "." + kv.first;
        for (const auto &elem : kv.second.arr) {
            out += "\n[[" + path + "]]\n";
            write_table(out, path, elem, true);
        }
    }
}

void flatten_scalars(const CfgValue &table, const std::string &prefix,
                     std::vector<std::pair<std::string, std::string>> &out)
{
    for (const auto &kv : table.table) {
        const std::string key = prefix.empty() ? kv.first : prefix + "." + kv.first;
        if (kv.second.type == CfgValue::Type::Table) {
            flatten_scalars(kv.second, key, out);
        } else if (kv.second.type != CfgValue::Type::Null &&
                   kv.second.type != CfgValue::Type::Array) {
            out.emplace_back(key, kv.second.as_string());
        }
    }
}

void mark_included(CfgValue &v)
{
    v._local = false;
    v._from_include = true;
    for (auto &kv : v.table) mark_included(kv.second);
    for (auto &e : v.arr) mark_included(e);
}

void merge_values(CfgValue &dst, const CfgValue &src, bool from_include)
{
    if (dst.type != CfgValue::Type::Table || src.type != CfgValue::Type::Table) return;
    for (const auto &kv : src.table) {
        CfgValue *found = dst.find(kv.first);
        if (!found) {
            dst.table.push_back(kv);
            CfgValue &added = dst.table.back().second;
            if (from_include) mark_included(added);
        } else if (from_include && found->_local) {
            // 主文件已定义的值优先于 include
            continue;
        } else if (found->type == CfgValue::Type::Table &&
                   kv.second.type == CfgValue::Type::Table) {
            merge_values(*found, kv.second, from_include);
        } else {
            *found = kv.second;
            if (from_include) mark_included(*found);
        }
    }
}

}  // namespace

const CfgValue *CfgValue::find(const std::string &key) const
{
    if (type != Type::Table) return nullptr;
    for (const auto &kv : table) if (kv.first == key) return &kv.second;
    return nullptr;
}

CfgValue *CfgValue::find(const std::string &key)
{
    if (type != Type::Table) return nullptr;
    for (auto &kv : table) if (kv.first == key) return &kv.second;
    return nullptr;
}

bool CfgValue::set(const std::string &key, CfgValue v)
{
    if (type != Type::Table) return false;
    CfgValue *found = find(key);
    if (found) *found = std::move(v);
    else table.emplace_back(key, std::move(v));
    return true;
}

std::string CfgValue::as_string() const
{
    switch (type) {
        case Type::Bool: return b ? "true" : "false";
        case Type::Int: return std::to_string(i);
        case Type::Float: return fmt_float(f);
        case Type::String: return s;
        default: return {};
    }
}

bool CfgValue::as_bool(bool fallback) const
{
    if (type == Type::Bool) return b;
    if (type == Type::Int) return i != 0;
    if (type == Type::Float) return f != 0.0;
    if (type == Type::String) {
        std::string l = s;
        std::transform(l.begin(), l.end(), l.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (l == "true" || l == "yes" || l == "on" || l == "1") return true;
        if (l == "false" || l == "no" || l == "off" || l == "0") return false;
    }
    return fallback;
}

i64 CfgValue::as_int(i64 fallback) const
{
    if (type == Type::Int) return i;
    if (type == Type::Bool) return b ? 1 : 0;
    if (type == Type::Float) return static_cast<i64>(f);
    if (type == Type::String) {
        char *end = nullptr;
        const i64 v = std::strtoll(s.c_str(), &end, 0);
        if (end && *end == '\0') return v;
    }
    return fallback;
}

f64 CfgValue::as_float(f64 fallback) const
{
    if (type == Type::Float) return f;
    if (type == Type::Int) return static_cast<f64>(i);
    if (type == Type::Bool) return b ? 1.0 : 0.0;
    if (type == Type::String) {
        char *end = nullptr;
        const f64 v = std::strtod(s.c_str(), &end);
        if (end && *end == '\0' && std::isfinite(v)) return v;
    }
    return fallback;
}

u32 CfgValue::numeric_count() const
{
    if (type == Type::Array) {
        u32 n = 0;
        for (const auto &e : arr) {
            if (e.type == Type::Int || e.type == Type::Float || e.type == Type::Bool) ++n;
            else return 0;
        }
        return n;
    }
    if (type == Type::String) {
        std::istringstream is(s);
        f64 v = 0.0;
        u32 n = 0;
        while (is >> v) ++n;
        return is.eof() ? n : 0;
    }
    return 0;
}

bool CfgValue::numeric_array(f64 *out, u32 count) const
{
    if (!out || count == 0) return false;
    if (type == Type::Array) {
        if (arr.size() != count) return false;
        for (u32 k = 0; k < count; ++k) {
            if (arr[k].type != Type::Int && arr[k].type != Type::Float &&
                arr[k].type != Type::Bool) return false;
            out[k] = arr[k].as_float();
            if (!std::isfinite(out[k])) return false;
        }
        return true;
    }
    if (type == Type::String) {
        std::istringstream is(s);
        for (u32 k = 0; k < count; ++k) {
            if (!(is >> out[k]) || !std::isfinite(out[k])) return false;
        }
        std::string rest;
        return !(is >> rest);
    }
    return false;
}

vec2 CfgValue::as_vec2(vec2 fallback) const
{
    f64 v[2] = {};
    return numeric_array(v, 2) ? vec2{static_cast<f32>(v[0]), static_cast<f32>(v[1])} : fallback;
}

vec3 CfgValue::as_vec3(vec3 fallback) const
{
    f64 v[3] = {};
    return numeric_array(v, 3)
        ? vec3{static_cast<f32>(v[0]), static_cast<f32>(v[1]), static_cast<f32>(v[2])}
        : fallback;
}

vec4 CfgValue::as_vec4(vec4 fallback) const
{
    f64 v[4] = {};
    return numeric_array(v, 4)
        ? vec4{static_cast<f32>(v[0]), static_cast<f32>(v[1]),
               static_cast<f32>(v[2]), static_cast<f32>(v[3])}
        : fallback;
}

bool CfgValue::color_hex(f32 rgba[4]) const
{
    if (!rgba || type != Type::String || s.empty() || s[0] != '#') return false;
    const std::string h = s.substr(1);
    auto hexval = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + c - 'a';
        if (c >= 'A' && c <= 'F') return 10 + c - 'A';
        return -1;
    };
    f32 vals[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (h.size() == 3) {
        for (int k = 0; k < 3; ++k) {
            const int d = hexval(h[static_cast<std::size_t>(k)]);
            if (d < 0) return false;
            vals[k] = (d * 17) / 255.0f;
        }
    } else if (h.size() == 6 || h.size() == 8) {
        for (std::size_t k = 0; k < h.size(); ++k) {
            const int d = hexval(h[k]);
            if (d < 0) return false;
            vals[k / 2] = (k % 2 == 0) ? (d * 16) / 255.0f
                                       : vals[k / 2] + d / 255.0f;
        }
        if (h.size() == 6) vals[3] = 1.0f;
    } else return false;
    for (int k = 0; k < 4; ++k) rgba[k] = vals[k];
    return true;
}

void CfgDoc::add_diag(u32 line, u32 column, const std::string &msg)
{
    failed_ = true;
    if (diags_.size() >= 64u) return;
    diags_.push_back({line, column, msg});
}

void CfgDoc::clear()
{
    root_ = CfgValue::make_table();
    source_path_.clear();
    includes_.clear();
    diags_.clear();
    fingerprint_ = 0;
    failed_ = false;
}

bool CfgDoc::parse_text(const std::string &text, const std::string &source,
                        const CfgParseOptions &opt)
{
    clear();
    source_path_ = source;
    std::vector<std::string> stack;
    Parser p(*this, opt, 0, stack);
    p.run(text);
    if (!ok()) {
        std::string first = diags_.empty() ? "parse failed" : diags_.front().message;
        log(LogLevel::Error, "cfg: %s:%u:%u: %s", source.c_str(),
            diags_.empty() ? 0u : diags_.front().line,
            diags_.empty() ? 0u : diags_.front().column, first.c_str());
        return false;
    }
    fingerprint_ = hash_bytes(reinterpret_cast<const u8 *>(text.data()), text.size());
    return true;
}

bool CfgDoc::parse_impl(const std::string &text, const std::string &source,
                        const CfgParseOptions &opt, u32 include_depth,
                        std::vector<std::string> &include_stack)
{
    source_path_ = source;
    Parser p(*this, opt, include_depth, include_stack);
    return p.run(text);
}

bool CfgDoc::load_file(const std::string &path, const CfgParseOptions &opt)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        clear();
        add_diag(0, 0, "cannot open config file: " + path);
        log(LogLevel::Error, "cfg: failed to open '%s'", path.c_str());
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    return parse_text(text, path, opt);
}

bool CfgDoc::save_file(const std::string &path) const
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        log(LogLevel::Error, "cfg: failed to write '%s'", path.c_str());
        return false;
    }
    const std::string text = serialize();
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return static_cast<bool>(out);
}

std::string CfgDoc::serialize() const
{
    std::string out = "# OctaEngine config\n";
    write_table(out, "", root_);
    return out;
}

const CfgValue *CfgDoc::get(const std::string &path) const
{
    if (!valid_name(path)) return nullptr;
    const CfgValue *cur = &root_;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t dot = path.find('.', start);
        const std::string part = path.substr(start, dot == std::string::npos
            ? std::string::npos : dot - start);
        cur = cur->find(part);
        if (!cur) return nullptr;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return cur;
}

bool CfgDoc::get_bool(const std::string &path, bool fallback) const
{
    const CfgValue *v = get(path);
    return v ? v->as_bool(fallback) : fallback;
}

i64 CfgDoc::get_int(const std::string &path, i64 fallback) const
{
    const CfgValue *v = get(path);
    return v ? v->as_int(fallback) : fallback;
}

f64 CfgDoc::get_float(const std::string &path, f64 fallback) const
{
    const CfgValue *v = get(path);
    return v ? v->as_float(fallback) : fallback;
}

std::string CfgDoc::get_string(const std::string &path, std::string fallback) const
{
    const CfgValue *v = get(path);
    return (v && v->type == CfgValue::Type::String) ? v->s : fallback;
}

vec2 CfgDoc::get_vec2(const std::string &path, vec2 fallback) const
{
    const CfgValue *v = get(path);
    return v ? v->as_vec2(fallback) : fallback;
}

vec3 CfgDoc::get_vec3(const std::string &path, vec3 fallback) const
{
    const CfgValue *v = get(path);
    return v ? v->as_vec3(fallback) : fallback;
}

vec4 CfgDoc::get_vec4(const std::string &path, vec4 fallback) const
{
    const CfgValue *v = get(path);
    if (!v) return fallback;
    f32 rgba[4] = {};
    if (v->color_hex(rgba)) return {rgba[0], rgba[1], rgba[2], rgba[3]};
    return v->as_vec4(fallback);
}

const std::vector<CfgValue> *CfgDoc::get_array(const std::string &path) const
{
    const CfgValue *v = get(path);
    return v ? v->as_array() : nullptr;
}

const std::vector<std::pair<std::string, CfgValue>> *CfgDoc::get_table(
    const std::string &path) const
{
    const CfgValue *v = get(path);
    return v ? v->as_table() : nullptr;
}

u32 CfgDoc::array_table_count(const std::string &name) const
{
    const std::vector<CfgValue> *a = get_array(name);
    if (!a) return 0;
    u32 n = 0;
    for (const auto &e : *a) if (e.type == CfgValue::Type::Table) ++n;
    return n;
}

const CfgValue *CfgDoc::array_table(const std::string &name, u32 index) const
{
    const std::vector<CfgValue> *a = get_array(name);
    if (!a || index >= a->size() || (*a)[index].type != CfgValue::Type::Table) return nullptr;
    return &(*a)[index];
}

bool CfgDoc::split_path(const std::string &path, std::vector<std::string> &out)
{
    if (!valid_name(path)) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t dot = path.find('.', start);
        out.push_back(path.substr(start, dot == std::string::npos
            ? std::string::npos : dot - start));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return true;
}

bool CfgDoc::set(const std::string &path, CfgValue v)
{
    std::vector<std::string> parts;
    if (!split_path(path, parts)) return false;
    CfgValue *cur = &root_;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        CfgValue *found = cur->find(parts[i]);
        if (!found) {
            cur->table.emplace_back(parts[i], CfgValue::make_table());
            found = &cur->table.back().second;
        }
        if (found->type != CfgValue::Type::Table) return false;
        cur = found;
    }
    return cur->set(parts.back(), std::move(v));
}

void CfgDoc::merge(const CfgDoc &other)
{
    merge_values(root_, other.root_, false);
    includes_.insert(includes_.end(), other.includes_.begin(), other.includes_.end());
}

bool CfgDoc::apply_to(ConfigRegistry &cfg, bool allow_dynamic,
                      std::vector<std::string> *applied) const
{
    std::vector<std::pair<std::string, std::string>> entries;
    flatten_scalars(root_, "", entries);

    // 阶段 1：全量校验，任何错误直接返回且不触碰旧值
    std::string err;
    for (const auto &kv : entries) {
        if (!cfg.exists(kv.first.c_str())) {
            if (!allow_dynamic) {
                log(LogLevel::Error, "cfg: unknown config key '%s'", kv.first.c_str());
                return false;
            }
            continue;  // register_dynamic 在阶段 2 自身校验
        }
        if (!cfg.validate_from_string(kv.first.c_str(), kv.second.c_str(), err)) {
            log(LogLevel::Error, "cfg: '%s': %s", kv.first.c_str(), err.c_str());
            return false;
        }
    }
    // 阶段 2：提交（合并 on_change 通知）
    const bool prev_batch = cfg.batch_persist();
    cfg.set_batch_persist(true);
    bool ok = true;
    for (const auto &kv : entries) {
        if (!cfg.exists(kv.first.c_str()) &&
            !cfg.register_dynamic(kv.first.c_str(), kv.second.c_str())) {
            ok = false;
            break;
        }
        if (!cfg.set_from_string(kv.first.c_str(), kv.second.c_str())) {
            ok = false;
            break;
        }
        if (applied) applied->push_back(kv.first);
    }
    cfg.set_batch_persist(prev_batch);
    return ok;
}

u64 CfgDoc::hash_bytes(const u8 *data, std::size_t size)
{
    u64 h = 1469598103934665603ull;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h ? h : 1ull;
}

}  // namespace octa
