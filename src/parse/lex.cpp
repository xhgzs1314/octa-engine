#include "parse/lex.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace octa::parse {

static u32 fnv1a(std::string_view s)
{
    u32 h = 2166136261u;
    for (char c : s) {
        h ^= static_cast<u8>(c);
        h *= 16777619u;
    }
    return h;
}

static u32 fnv1a_fold(std::string_view s)
{
    u32 h = 2166136261u;
    for (char c : s) {
        char lc = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        h ^= static_cast<u8>(lc);
        h *= 16777619u;
    }
    return h;
}

static bool char_equal_fold(char a, char b)
{
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    return a == b;
}

const char *token_kind_name(TokenKind k)
{
    switch (k) {
    case TokenKind::Eof: return "eof";
    case TokenKind::Unknown: return "unknown";
    case TokenKind::Ident: return "ident";
    case TokenKind::Keyword: return "keyword";
    case TokenKind::Number: return "number";
    case TokenKind::String: return "string";
    case TokenKind::Punct: return "punct";
    }
    return "?";
}

// ---------------------------------------------------------------- Source
static bool decode_utf8(std::string_view raw, std::vector<char32_t> &cps,
                        std::vector<u32> &cp_byte, DiagSink *diag, const std::string &name)
{
    auto fail = [&](const char *msg) {
        if (diag) {
            Diag d;
            d.level = DiagLevel::Error;
            d.code = ErrBadUtf8;
            d.message = std::string(name) + ": " + msg;
            diag->push(std::move(d));
        }
        return false;
    };
    const u8 *base = reinterpret_cast<const u8 *>(raw.data());
    const u8 *p = base;
    const u8 *end = p + raw.size();
    while (p < end) {
        const u32 byte_off = static_cast<u32>(p - base);
        const u8 b0 = *p;
        if (b0 < 0x80u) {
            cps.push_back(static_cast<char32_t>(b0));
            cp_byte.push_back(byte_off);
            ++p;
            continue;
        }
        u32 need = 0;
        char32_t cp = 0;
        if ((b0 & 0xE0u) == 0xC0u) {
            need = 1;
            cp = b0 & 0x1Fu;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            need = 2;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            need = 3;
            cp = b0 & 0x07u;
        } else {
            return fail("invalid UTF-8 lead byte");
        }
        if (static_cast<u32>(end - p) < need + 1) return fail("truncated UTF-8 sequence");
        for (u32 i = 1; i <= need; ++i) {
            const u8 b = p[i];
            if ((b & 0xC0u) != 0x80u) return fail("invalid UTF-8 continuation byte");
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (need == 1 && cp < 0x80u) return fail("overlong UTF-8 encoding");
        if (need == 2 && cp < 0x800u) return fail("overlong UTF-8 encoding");
        if (need == 3 && cp < 0x10000u) return fail("overlong UTF-8 encoding");
        if (cp >= 0xD800u && cp <= 0xDFFFu) return fail("UTF-8 surrogate code point");
        if (cp > 0x10FFFFu) return fail("UTF-8 code point out of range");
        cps.push_back(cp);
        cp_byte.push_back(byte_off);
        p += need + 1;
    }
    cp_byte.push_back(static_cast<u32>(raw.size()));
    return true;
}

bool Source::from_text(std::string_view raw_utf8, std::string_view name, DiagSink *diag)
{
    name_ = std::string(name);
    // 先归一化换行（CRLF/CR -> LF）再解码，保证码点/字节切片与 text_ 一致
    std::string norm;
    norm.reserve(raw_utf8.size());
    for (std::size_t i = 0; i < raw_utf8.size(); ++i) {
        const char c = raw_utf8[i];
        if (c == '\r') {
            if (i + 1 < raw_utf8.size() && raw_utf8[i + 1] == '\n') continue;  // LF 由下个字符产出
            norm.push_back('\n');
            continue;
        }
        norm.push_back(c);
    }
    cps_.clear();
    cp_byte_.clear();
    if (!decode_utf8(norm, cps_, cp_byte_, diag, name_)) return false;
    text_ = std::move(norm);
    build_tables();
    return true;
}

bool Source::load_file(const std::string &path, DiagSink *diag)
{
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (diag) {
            Diag d;
            d.level = DiagLevel::Error;
            d.code = ErrSyntax;
            d.message = "cannot open file: " + path;
            diag->push(std::move(d));
        }
        return false;
    }
    std::string raw;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) raw.append(buf, n);
    std::fclose(f);
    return from_text(raw, path, diag);
}

void Source::build_tables()
{
    line_start_cp_.clear();
    line_start_cp_.push_back(0);
    for (u32 i = 0; i < cps_.size(); ++i) {
        if (cps_[i] == U'\n') line_start_cp_.push_back(i + 1);
    }
}

int Source::line_of(u32 cp_index) const
{
    u32 lo = 0, hi = static_cast<u32>(line_start_cp_.size());
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (line_start_cp_[mid] <= cp_index) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return static_cast<int>(lo);
}

u32 Source::line_begin_cp(int line1) const
{
    if (line1 < 1 || static_cast<u32>(line1) > line_start_cp_.size()) {
        return static_cast<u32>(cps_.size());
    }
    return line_start_cp_[static_cast<u32>(line1) - 1];
}

std::string Source::line_text(int line1) const
{
    if (line1 < 1 || static_cast<u32>(line1) > line_start_cp_.size()) return {};
    const u32 begin = line_start_cp_[static_cast<u32>(line1) - 1];
    u32 end = begin;
    while (end < cps_.size() && cps_[end] != U'\n') ++end;
    const u32 b = byte_of(begin);
    const u32 e = byte_of(end);
    return b <= e ? text_.substr(b, e - b) : std::string();
}

// ---------------------------------------------------------------- Lexer 基础
LexerConfig::LexerConfig()
{
    escape_table['n'] = '\n';
    escape_table['t'] = '\t';
    escape_table['r'] = '\r';
    escape_table['0'] = '\0';
    escape_table['a'] = '\a';
    escape_table['b'] = '\b';
    escape_table['f'] = '\f';
    escape_table['v'] = '\v';
    escape_table['\\'] = '\\';
    escape_table['\''] = '\'';
    escape_table['\"'] = '\"';
}

static bool default_ident_start(char32_t c)
{
    return (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') || c == U'_';
}

static bool default_ident_cont(char32_t c)
{
    return (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') || (c >= U'0' && c <= U'9') ||
           c == U'_';
}

Lexer::Lexer(const Source &src, const LexerConfig &cfg, DiagSink *diag)
    : src_(src), cfg_(cfg), diag_(diag)
{
    build_keyword_table();
    build_operator_buckets();
}

void Lexer::build_keyword_table()
{
    const u32 n = static_cast<u32>(cfg_.keywords.size());
    u32 cap = 16;
    while (cap < n * 4) cap <<= 1;
    kw_slots_.assign(cap, KwEntry{});
    kw_mask_ = cap - 1;
    for (std::string_view kw : cfg_.keywords) {
        const u32 h = cfg_.case_insensitive_keywords ? fnv1a_fold(kw) : fnv1a(kw);
        u32 i = h & kw_mask_;
        while (kw_slots_[i].hash != 0) i = (i + 1) & kw_mask_;
        kw_slots_[i].hash = h;
        kw_slots_[i].hash_lo = fnv1a_fold(kw);
        kw_slots_[i].text = kw;
    }
}

const Lexer::KwEntry *Lexer::find_keyword(std::string_view ident, bool case_insensitive) const
{
    if (kw_slots_.empty()) return nullptr;
    const u32 h = case_insensitive ? fnv1a_fold(ident) : fnv1a(ident);
    u32 i = h & kw_mask_;
    while (kw_slots_[i].hash != 0) {
        const KwEntry &e = kw_slots_[i];
        const bool hash_hit = case_insensitive ? (e.hash_lo == h) : (e.hash == h);
        if (hash_hit) {
            const bool text_match =
                case_insensitive
                    ? (e.text.size() == ident.size() &&
                       std::equal(ident.begin(), ident.end(), e.text.begin(), char_equal_fold))
                    : e.text == ident;
            if (text_match) return &e;
        }
        i = (i + 1) & kw_mask_;
    }
    return nullptr;
}

static bool decode_operator_cps(std::string_view s, std::vector<char32_t> &out)
{
    out.clear();
    std::size_t i = 0;
    while (i < s.size()) {
        const u8 b0 = static_cast<u8>(s[i]);
        u32 need = 0;
        char32_t cp = 0;
        if (b0 < 0x80u) {
            cp = b0;
            need = 0;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            cp = b0 & 0x1Fu;
            need = 1;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            cp = b0 & 0x0Fu;
            need = 2;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            cp = b0 & 0x07u;
            need = 3;
        } else {
            return false;
        }
        if (i + need >= s.size()) return false;
        for (u32 k = 1; k <= need; ++k) {
            const u8 b = static_cast<u8>(s[i + k]);
            if ((b & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        out.push_back(cp);
        i += need + 1;
    }
    return !out.empty();
}

void Lexer::build_operator_buckets()
{
    op_buckets_.clear();
    for (std::string_view op : cfg_.operators) {
        std::vector<char32_t> cps;
        if (!decode_operator_cps(op, cps)) continue;
        op_buckets_[cps[0]].push_back(std::move(cps));
    }
    for (auto &kv : op_buckets_) {
        std::sort(kv.second.begin(), kv.second.end(),
                  [](const std::vector<char32_t> &a, const std::vector<char32_t> &b) {
                      return a.size() > b.size();
                  });
    }
}

bool Lexer::is_ident_start(char32_t c) const
{
    return cfg_.ident_start ? cfg_.ident_start(c) : default_ident_start(c);
}

bool Lexer::is_ident_cont(char32_t c) const
{
    return cfg_.ident_cont ? cfg_.ident_cont(c) : default_ident_cont(c);
}

bool Lexer::is_punct(char32_t c) const
{
    if (op_buckets_.count(c) != 0) return true;
    if (c > 127) return false;
    const char ch = static_cast<char>(c);
    static const char kDefaultPunct[] = "!?#$%&()*+,-./:;<=>@[]^{|}~";
    if (ch != '\0' && std::strchr(kDefaultPunct, ch) != nullptr) return true;
    if (!cfg_.extra_punct.empty() && cfg_.extra_punct.find(ch) != std::string_view::npos) {
        return true;
    }
    return false;
}

std::string_view Lexer::slice(u32 cp_begin, u32 cp_end) const
{
    const u32 b = src_.byte_of(cp_begin);
    const u32 e = src_.byte_of(cp_end);
    if (b > e || e > src_.text().size()) return {};
    return std::string_view(src_.text()).substr(b, e - b);
}

void Lexer::diag(DiagLevel level, u32 code, u32 line, u32 col, const std::string &msg)
{
    if (!diag_) return;
    Diag d;
    d.level = level;
    d.code = code;
    d.line = line;
    d.col = col;
    d.message = msg;
    diag_->push(std::move(d));
}

void Lexer::reset(u32 cp_pos)
{
    pos_ = cp_pos;
    stopped_ = false;
    const int l = src_.line_of(cp_pos);
    line_ = static_cast<u32>(l);
    col_ = cp_pos - src_.line_begin_cp(l) + 1;
}

// ---------------------------------------------------------------- 琐碎字符
void Lexer::skip_trivia()
{
    for (;;) {
        if (pos_ >= src_.size()) return;
        const char32_t c = src_.at(pos_);
        if (c == U'\n') {
            ++line_;
            col_ = 1;
            ++pos_;
            continue;
        }
        if (c == U' ' || c == U'\t' || c == U'\f' || c == U'\v' || c == U'\r') {
            ++pos_;
            ++col_;
            continue;
        }
        if ((cfg_.comments & LexerConfig::kLineSlashes) && c == U'/' &&
            src_.at(pos_ + 1) == U'/') {
            while (pos_ < src_.size() && src_.at(pos_) != U'\n') {
                ++pos_;
                ++col_;
            }
            continue;
        }
        if ((cfg_.comments & LexerConfig::kDashDash) && c == U'-' &&
            src_.at(pos_ + 1) == U'-') {
            while (pos_ < src_.size() && src_.at(pos_) != U'\n') {
                ++pos_;
                ++col_;
            }
            continue;
        }
        if ((cfg_.comments & LexerConfig::kHash) && c == U'#') {
            while (pos_ < src_.size() && src_.at(pos_) != U'\n') {
                ++pos_;
                ++col_;
            }
            continue;
        }
        if ((cfg_.comments & LexerConfig::kBlock) && c == U'/' && src_.at(pos_ + 1) == U'*') {
            pos_ += 2;
            col_ += 2;
            bool closed = false;
            while (pos_ < src_.size()) {
                if (src_.at(pos_) == U'*' && src_.at(pos_ + 1) == U'/') {
                    pos_ += 2;
                    col_ += 2;
                    closed = true;
                    break;
                }
                if (src_.at(pos_) == U'\n') {
                    ++line_;
                    col_ = 1;
                } else {
                    ++col_;
                }
                ++pos_;
            }
            if (!closed) {
                diag(DiagLevel::Error, ErrUnterminatedString, line_, col_,
                     "unterminated block comment");
            }
            continue;
        }
        return;
    }
}

// ---------------------------------------------------------------- 子词法
void Lexer::lex_ident(Token &out)
{
    const u32 begin = pos_;
    const u32 bcol = col_;
    ++pos_;
    ++col_;
    while (pos_ < src_.size() && is_ident_cont(src_.at(pos_))) {
        ++pos_;
        ++col_;
    }
    out.text = slice(begin, pos_);
    out.byte_off = src_.byte_of(begin);
    out.byte_len = src_.byte_of(pos_) - out.byte_off;
    out.kind = find_keyword(out.text, cfg_.case_insensitive_keywords) ? TokenKind::Keyword
                                                                     : TokenKind::Ident;
    out.line = line_;
    out.col = bcol;
}

void Lexer::lex_number(Token &out)
{
    const u32 begin = pos_;
    const u32 bcol = col_;
    out.kind = TokenKind::Number;
    out.line = line_;
    out.col = bcol;

    char32_t c = src_.at(pos_);
    u32 radix = 10;
    if (c == U'0') {
        const char32_t n = src_.at(pos_ + 1);
        if ((n == U'x' || n == U'X') && cfg_.allow_hex) {
            radix = 16;
            pos_ += 2;
            col_ += 2;
        } else if ((n == U'b' || n == U'B') && cfg_.allow_binary) {
            radix = 2;
            pos_ += 2;
            col_ += 2;
        } else if ((n == U'o' || n == U'O') && cfg_.allow_octal) {
            radix = 8;
            pos_ += 2;
            col_ += 2;
        }
    }
    auto digit_val = [](char32_t d) -> int {
        if (d >= U'0' && d <= U'9') return static_cast<int>(d - U'0');
        if (d >= U'a' && d <= U'f') return static_cast<int>(d - U'a') + 10;
        if (d >= U'A' && d <= U'F') return static_cast<int>(d - U'A') + 10;
        return -1;
    };

    u64 acc = 0;
    bool any = false;
    bool ovf = false;
    const u64 max_acc = radix == 10 ? static_cast<u64>(INT64_MAX) : UINT64_MAX;
    while (pos_ < src_.size()) {
        const int v = digit_val(src_.at(pos_));
        if (v < 0 || v >= static_cast<int>(radix)) break;
        any = true;
        if (acc > (max_acc - static_cast<u64>(v)) / radix) {
            ovf = true;
            acc = max_acc;
        } else {
            acc = acc * radix + static_cast<u64>(v);
        }
        ++pos_;
        ++col_;
    }

    if (radix == 10 && cfg_.allow_float) {
        const char32_t p1 = src_.at(pos_);
        const char32_t p2 = src_.at(pos_ + 1);
        const char32_t p3 = src_.at(pos_ + 2);
        bool is_float = false;
        if (p1 == U'.' && p2 >= U'0' && p2 <= U'9') is_float = true;
        if ((p1 == U'e' || p1 == U'E') && any) {
            if (p2 >= U'0' && p2 <= U'9') is_float = true;
            else if ((p2 == U'+' || p2 == U'-') && p3 >= U'0' && p3 <= U'9') is_float = true;
        }
        if (is_float) {
            if (p1 == U'.') {
                ++pos_;
                ++col_;
                while (pos_ < src_.size() && src_.at(pos_) >= U'0' && src_.at(pos_) <= U'9') {
                    ++pos_;
                    ++col_;
                }
            }
            if (src_.at(pos_) == U'e' || src_.at(pos_) == U'E') {
                ++pos_;
                ++col_;
                if (src_.at(pos_) == U'+' || src_.at(pos_) == U'-') {
                    ++pos_;
                    ++col_;
                }
                while (pos_ < src_.size() && src_.at(pos_) >= U'0' && src_.at(pos_) <= U'9') {
                    ++pos_;
                    ++col_;
                }
            }
            num_scratch_.assign(slice(begin, pos_));
            char *endp = nullptr;
            out.float_value = std::strtod(num_scratch_.c_str(), &endp);
            out.is_float = true;
            out.text = slice(begin, pos_);
            out.byte_off = src_.byte_of(begin);
            out.byte_len = src_.byte_of(pos_) - out.byte_off;
            return;
        }
    }

    if (radix != 10 && !any) {
        diag(DiagLevel::Error, ErrSyntax, line_, bcol, "malformed radix number literal");
    }
    if (ovf || acc > static_cast<u64>(INT64_MAX)) {
        diag(DiagLevel::Error, ErrNumericOverflow, line_, bcol,
             "integer literal overflows int64");
        out.overflow = true;
    }
    out.int_value = acc > static_cast<u64>(INT64_MAX) ? INT64_MAX : static_cast<i64>(acc);
    out.text = slice(begin, pos_);
    out.byte_off = src_.byte_of(begin);
    out.byte_len = src_.byte_of(pos_) - out.byte_off;
}

void Lexer::lex_string(Token &out)
{
    const u32 begin = pos_;
    const u32 bline = line_;
    const u32 bcol = col_;
    const char32_t quote = static_cast<char32_t>(static_cast<u8>(cfg_.string_quote));
    ++pos_;
    ++col_;
    bool closed = false;
    while (pos_ < src_.size()) {
        const char32_t c = src_.at(pos_);
        if (c == quote) {
            ++pos_;
            ++col_;
            closed = true;
            break;
        }
        if (c == U'\\' && cfg_.escape_sequences) {
            ++pos_;
            ++col_;
            if (pos_ < src_.size()) {
                const char32_t e = src_.at(pos_);
                if (e == U'\n') {
                    ++line_;
                    col_ = 1;
                } else {
                    ++col_;
                }
                ++pos_;
                if (e < 128 && cfg_.escape_table[static_cast<u8>(e)] == 0) {
                    diag(DiagLevel::Error, ErrBadEscape, bline, bcol, "invalid escape sequence");
                }
            }
            continue;
        }
        if (c == U'\n') {
            ++line_;
            col_ = 1;
        } else {
            ++col_;
        }
        ++pos_;
    }
    if (!closed) {
        diag(DiagLevel::Error, ErrUnterminatedString, bline, bcol, "unterminated string literal");
    }
    out.kind = TokenKind::String;
    out.line = bline;
    out.col = bcol;
    out.text = slice(begin, pos_);
    out.byte_off = src_.byte_of(begin);
    out.byte_len = src_.byte_of(pos_) - out.byte_off;
}

bool Lexer::match_operator(Token &out)
{
    const u32 begin = pos_;
    const char32_t c = src_.at(pos_);
    auto it = op_buckets_.find(c);
    if (it == op_buckets_.end()) return false;
    const u32 bline = line_;
    const u32 bcol = col_;
    for (const std::vector<char32_t> &op : it->second) {
        bool all = true;
        for (std::size_t i = 0; i < op.size(); ++i) {
            if (src_.at(begin + static_cast<u32>(i)) != op[i]) {
                all = false;
                break;
            }
        }
        if (!all) continue;
        pos_ += static_cast<u32>(op.size());
        col_ += static_cast<u32>(op.size());
        out.kind = TokenKind::Punct;
        out.line = bline;
        out.col = bcol;
        out.text = slice(begin, pos_);
        out.byte_off = src_.byte_of(begin);
        out.byte_len = src_.byte_of(pos_) - out.byte_off;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 主循环
void Lexer::next(Token &out)
{
    out = Token{};
    if (stopped_) return;
    skip_trivia();
    if (pos_ >= src_.size()) return;

    const u32 begin = pos_;
    const u32 bline = line_;
    const u32 bcol = col_;
    auto finish = [&](TokenKind k) {
        out.kind = k;
        out.line = bline;
        out.col = bcol;
        out.text = slice(begin, pos_);
        out.byte_off = src_.byte_of(begin);
        out.byte_len = src_.byte_of(pos_) - out.byte_off;
    };

    const char32_t c = src_.at(pos_);
    if (c >= U'0' && c <= U'9') {
        lex_number(out);
        return;
    }
    if (c == U'.' && cfg_.allow_dot_number && src_.at(pos_ + 1) >= U'0' &&
        src_.at(pos_ + 1) <= U'9') {
        lex_number(out);
        return;
    }
    if (is_ident_start(c)) {
        lex_ident(out);
        return;
    }
    if (c == static_cast<char32_t>(static_cast<u8>(cfg_.string_quote))) {
        lex_string(out);
        return;
    }
    if (match_operator(out)) return;
    if (is_punct(c)) {
        ++pos_;
        ++col_;
        finish(TokenKind::Punct);
        return;
    }

    ++pos_;
    ++col_;
    finish(TokenKind::Unknown);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "unknown character U+%04X", static_cast<unsigned>(c));
    diag(DiagLevel::Error, ErrUnknownChar, bline, bcol, buf);
    if (cfg_.unknown_policy == LexerConfig::UnknownPolicy::Stop) stopped_ = true;
}

std::vector<Token> Lexer::tokenize()
{
    std::vector<Token> out;
    for (;;) {
        Token t;
        next(t);
        const bool eof = t.kind == TokenKind::Eof;
        out.push_back(std::move(t));
        if (eof) break;
    }
    return out;
}

bool decode_string(const Token &t, const LexerConfig &cfg, std::string &out)
{
    if (t.kind != TokenKind::String || t.text.size() < 1) return false;
    std::string_view body = t.text;
    const char quote = cfg.string_quote;
    const bool closed = body.size() >= 2 && body.back() == quote;
    if (!body.empty() && body.front() == quote) body.remove_prefix(1);
    if (closed) body.remove_suffix(1);
    out.clear();
    out.reserve(body.size());
    bool ok = true;
    for (u32 i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (c != '\\' || !cfg.escape_sequences) {
            out.push_back(c);
            continue;
        }
        if (i + 1 < body.size()) {
            const unsigned char e = static_cast<unsigned char>(body[i + 1]);
            if (e < 128 && cfg.escape_table[e] != 0) {
                out.push_back(cfg.escape_table[static_cast<u8>(e)]);
                ++i;
                continue;
            }
        }
        ok = false;
        out.push_back(c);
    }
    return ok;
}

}  // namespace octa::parse
