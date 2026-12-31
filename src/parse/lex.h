#pragma once

#include "core/types.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace octa::parse {

// ---------------------------------------------------------------- 诊断
enum class DiagLevel : u8 { Error = 0, Warning = 1 };

enum : u32 {
    ErrUnknownChar = 1,
    ErrBadUtf8 = 2,
    ErrUnterminatedString = 3,
    ErrBadEscape = 4,
    ErrNumericOverflow = 5,
    ErrSyntax = 6,
    ErrTooDeep = 7,
};

struct Diag {
    DiagLevel level = DiagLevel::Error;
    u32 code = 0;
    u32 line = 0;  // 1-based
    u32 col = 0;   // 1-based
    std::string message;
};

struct DiagSink {
    std::vector<Diag> entries;
    u32 max_entries = 64;
    u32 dropped = 0;

    void push(Diag d)
    {
        if (entries.size() < max_entries) {
            entries.push_back(std::move(d));
        } else {
            ++dropped;
        }
    }
    bool has_errors() const
    {
        for (const Diag &d : entries) {
            if (d.level == DiagLevel::Error) return true;
        }
        return false;
    }
    void clear()
    {
        entries.clear();
        dropped = 0;
    }
};

// ---------------------------------------------------------------- 源文本
// UTF-8 解码为码点数组，换行归一化为 '\n'；保留码点 -> 字节偏移映射与行表。
class Source {
public:
    bool from_text(std::string_view raw_utf8, std::string_view name, DiagSink *diag = nullptr);
    bool load_file(const std::string &path, DiagSink *diag = nullptr);

    const std::string &name() const { return name_; }
    const std::string &text() const { return text_; }
    const std::vector<char32_t> &codepoints() const { return cps_; }
    u32 size() const { return static_cast<u32>(cps_.size()); }
    char32_t at(u32 cp_index) const
    {
        return cp_index < cps_.size() ? cps_[cp_index] : static_cast<char32_t>(0);
    }
    u32 byte_of(u32 cp_index) const
    {
        return cp_index < cp_byte_.size() ? cp_byte_[cp_index]
                                          : static_cast<u32>(text_.size());
    }
    int line_of(u32 cp_index) const;
    u32 line_begin_cp(int line1) const;  // 行首码点索引（越界返回文件尾）
    std::string line_text(int line1) const;

private:
    void build_tables();
    std::string name_;
    std::string text_;                 // 归一化后的源文本（token 切片指向此处）
    std::vector<char32_t> cps_;
    std::vector<u32> cp_byte_;
    std::vector<u32> line_start_cp_;   // 每行起始码点索引
};

// ---------------------------------------------------------------- 词法单元
enum class TokenKind : u8 { Eof, Unknown, Ident, Keyword, Number, String, Punct };

const char *token_kind_name(TokenKind k);

struct Token {
    TokenKind kind = TokenKind::Eof;
    u32 line = 1;        // 1-based
    u32 col = 1;         // 1-based（码点列）
    u32 byte_off = 0;    // 切片位于 Source::text()（归一化缓冲）内
    u32 byte_len = 0;
    std::string_view text;
    i64 int_value = 0;
    f64 float_value = 0.0;
    bool is_float = false;
    bool overflow = false;  // 整数溢出（值已饱和），文本为唯一真相
};

// 解码字符串 token（去掉引号并按配置转义表还原）；失败返回 false，out 保持原样。
struct LexerConfig;
bool decode_string(const Token &t, const LexerConfig &cfg, std::string &out);

// ---------------------------------------------------------------- 词法配置
struct LexerConfig {
    enum CommentStyle : u32 {
        kLineSlashes = 1u << 0,  // // 行注释
        kBlock = 1u << 1,        // /* */ 块注释
        kHash = 1u << 2,         // # 行注释
        kDashDash = 1u << 3,     // -- 行注释
    };

    u32 comments = kLineSlashes | kBlock;
    std::vector<std::string_view> keywords;
    std::vector<std::string_view> operators;  // 最长匹配优先
    bool case_insensitive_keywords = false;

    bool allow_hex = true;
    bool allow_octal = true;    // 0o 前缀
    bool allow_binary = true;   // 0b 前缀
    bool allow_float = true;
    bool allow_dot_number = true;  // .5 形式

    char string_quote = '"';
    bool escape_sequences = true;
    char escape_table[256] = {};  // '\\' 后字符 -> 还原字符；0 表示非法转义

    // 空函数指针 = 内置规则 [A-Za-z_][A-Za-z0-9_]*
    bool (*ident_start)(char32_t) = nullptr;
    bool (*ident_cont)(char32_t) = nullptr;
    std::string_view extra_punct;  // 追加单字符标点

    enum class UnknownPolicy : u8 { RecordAndSkip, Stop };
    UnknownPolicy unknown_policy = UnknownPolicy::RecordAndSkip;

    LexerConfig();  // 填默认转义表
};

// ---------------------------------------------------------------- 词法器
// 流式单步推进，零分配；token 文本指向 Source 缓冲（无需拷贝）。
class Lexer {
public:
    Lexer(const Source &src, const LexerConfig &cfg = {}, DiagSink *diag = nullptr);

    void next(Token &out);
    std::vector<Token> tokenize();  // 含末尾 Eof

    u32 position() const { return pos_; }        // 码点位置
    void reset(u32 cp_pos = 0);                  // 重新定位（行/列自动重算）
    bool stopped() const { return stopped_; }

private:
    bool is_ident_start(char32_t c) const;
    bool is_ident_cont(char32_t c) const;
    bool is_punct(char32_t c) const;

    const Source &src_;
    const LexerConfig cfg_;  // 按值持有，允许调用方传临时配置
    DiagSink *diag_;
    u32 pos_ = 0;
    u32 line_ = 1;
    u32 col_ = 1;
    bool stopped_ = false;
    std::string num_scratch_;

    // 关键字开放寻址哈希表（构建期一次性生成）
    struct KwEntry {
        u32 hash_lo = 0;  // 小写化 FNV（大小写不敏感查找用）
        u32 hash = 0;
        std::string_view text;
    };
    std::vector<KwEntry> kw_slots_;
    u32 kw_mask_ = 0;
    void build_keyword_table();
    const KwEntry *find_keyword(std::string_view ident, bool case_insensitive) const;

    // 操作符按首字符 ASCII 分桶，桶内按长度降序
    // 首码点 -> 操作符码点序列桶（桶内按长度降序），支持 ASCII 与非 ASCII 操作符
    std::unordered_map<char32_t, std::vector<std::vector<char32_t>>> op_buckets_;
    void build_operator_buckets();

    std::string_view slice(u32 cp_begin, u32 cp_end) const;
    void diag(DiagLevel level, u32 code, u32 line, u32 col, const std::string &msg);
    void skip_trivia();
    void lex_ident(Token &out);
    void lex_number(Token &out);
    void lex_string(Token &out);
    bool match_operator(Token &out);
};

}  // namespace octa::parse
