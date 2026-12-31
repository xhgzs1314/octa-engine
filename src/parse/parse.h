#pragma once

#include "parse/lex.h"

#include <cassert>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace octa::parse {

// ---------------------------------------------------------------- AST arena
// Slot 为 8 字节值（tag + 索引）；字符串/整数/浮点存独立池，节点字段存连续池。
struct Slot {
    enum class Tag : u8 { Nil = 0, Node, List, Str, Int, Float, Bool };
    Tag tag = Tag::Nil;
    u32 index = 0;

    static Slot nil() { return {}; }
    static Slot node(u32 i) { return {Tag::Node, i}; }
    static Slot list(u32 i) { return {Tag::List, i}; }
    static Slot str(u32 i) { return {Tag::Str, i}; }
    static Slot integer(u32 i) { return {Tag::Int, i}; }
    static Slot real(u32 i) { return {Tag::Float, i}; }
    static Slot boolean(u32 i) { return {Tag::Bool, i}; }
    bool is(Tag t) const { return tag == t; }
};

class Ast {
public:
    // kind 顺序注册；id 即注册顺序，名称与字段数用于诊断与断言。
    u32 register_kind(std::string_view name, u32 field_count);
    const char *kind_name(u32 kind) const;
    u32 kind_field_count(u32 kind) const;

    Slot mk(u32 kind, u32 line, u32 col, const std::vector<Slot> &fields);
    Slot mk(u32 kind, u32 line, u32 col, std::initializer_list<Slot> fields);
    Slot make_list(std::vector<Slot> items);  // 一次性入库
    void append(Slot list, Slot item);
    Slot str(std::string_view s);
    Slot integer(i64 v);
    Slot real(f64 v);
    Slot boolean(bool v);

    u32 kind(Slot n) const;
    u32 line(Slot n) const;
    u32 col(Slot n) const;
    u32 field_count(Slot n) const;
    Slot field(Slot n, u32 i) const;
    u32 list_size(Slot l) const;
    Slot list_get(Slot l, u32 i) const;
    std::string_view get_str(Slot s) const;
    i64 get_int(Slot s) const;
    f64 get_float(Slot s) const;
    bool get_bool(Slot s) const;

    u32 node_count() const { return static_cast<u32>(nodes_.size()); }

private:
    struct NodeRec {
        u32 kind = 0;
        u32 line = 0;
        u32 col = 0;
        u32 field_start = 0;
        u32 field_count = 0;
    };
    std::vector<NodeRec> nodes_;
    std::vector<Slot> field_pool_;
    std::vector<std::vector<Slot>> lists_;
    std::vector<std::string> str_pool_;
    std::vector<i64> int_pool_;
    std::vector<f64> float_pool_;
    std::vector<bool> bool_pool_;
    std::vector<std::string> kind_names_;
    std::vector<u32> kind_fields_;
};

// ---------------------------------------------------------------- token 流
// 递归下降与 Pratt 消费 token 的统一接口；两种流均支持任意回溯。
struct TokenSource {
    virtual ~TokenSource() = default;
    virtual const Token &peek(u32 ahead = 0) = 0;
    virtual void advance() = 0;
    virtual u32 position() const = 0;
    virtual bool rewind(u32 pos) = 0;
    virtual bool eof() = 0;
};

class VectorStream : public TokenSource {
public:
    explicit VectorStream(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}
    const Token &peek(u32 ahead = 0) override;
    void advance() override;
    u32 position() const override { return pos_; }
    bool rewind(u32 pos) override;
    bool eof() override;
    const Token &at(u32 i) const { return tokens_[i]; }

private:
    std::vector<Token> tokens_;
    u32 pos_ = 0;
};

// lexer 直驱：按需读取并保留已读 token，支持任意前瞻与任意回溯。
// preload 为构造时预读的 token 数（性能参数，不影响行为）。
class LiveStream : public TokenSource {
public:
    explicit LiveStream(Lexer &lexer, u32 preload = 8) : lexer_(lexer)
    {
        ensure(preload);
    }
    const Token &peek(u32 ahead = 0) override;
    void advance() override;
    u32 position() const override { return abs_; }
    bool rewind(u32 pos) override;
    bool eof() override;

private:
    void ensure(u32 ahead);
    Lexer &lexer_;
    std::vector<Token> buf_;  // 已读 token（含末尾 Eof），按绝对位置索引
    u32 abs_ = 0;
    bool saw_eof_ = false;
};

// ---------------------------------------------------------------- 解析器基类
// 手写递归下降原语：advance/accept/expect/mark/rollback/sync_to；无异常，
// 错误进 DiagSink 并置 failed_。原语公开供继承实现与 Pratt 引擎直接使用。
class ParserBase {
public:
    explicit ParserBase(TokenSource &ts, DiagSink &diag) : ts_(&ts), diag_(diag) {}

    bool failed() const { return failed_; }
    u32 error_count() const { return errors_; }
    void set_max_errors(u32 n) { max_errors_ = n; }
    void set_max_depth(u32 n) { max_depth_ = n; }

    const Token &peek(u32 ahead = 0) { return ts_->peek(ahead); }
    void advance() { ts_->advance(); }
    bool eof() { return ts_->eof(); }

    u32 mark() { return ts_->position(); }
    bool rollback(u32 m) { return ts_->rewind(m); }

    bool accept(TokenKind k, Token *out = nullptr);
    bool accept_punct(std::string_view s, Token *out = nullptr);
    bool accept_kw(std::string_view s, Token *out = nullptr);
    const Token &expect(TokenKind k, const char *what);
    const Token &expect_punct(std::string_view s, const char *what);
    const Token &expect_kw(std::string_view s, const char *what);
    const Token &expect_ident(const char *what);

    void error(const char *msg, const Token &at);
    // panic 恢复：前进到指定 token 集合（含 Eof）。
    void sync_to(std::initializer_list<TokenKind> kinds);
    template <class Pred>
    void sync_while_not(Pred stop)
    {
        while (!eof() && !stop(peek())) advance();
    }

    // 递归深度保护：enter() 返回 false 表示超限并已记错误。
    bool enter();
    void leave();

    TokenSource *ts_;
    DiagSink &diag_;
    bool failed_ = false;
    u32 errors_ = 0;
    u32 max_errors_ = 64;
    u32 depth_ = 0;
    u32 max_depth_ = 256;
};

// ---------------------------------------------------------------- Pratt 引擎
enum class Assoc : u8 { Left, Right };

struct BinaryRule {
    TokenKind kind = TokenKind::Punct;
    std::string_view text;  // 空 = 仅按 kind 匹配；否则 Punct 文本精确匹配
    u8 precedence = 0;
    Assoc assoc = Assoc::Left;
};

// 二元运算符优先级/结合性表；构建期排序，运行期二分查找。
class BinaryOpTable {
public:
    void set(std::vector<BinaryRule> rules);
    void add(const BinaryRule &rule);
    const BinaryRule *find(TokenKind k, std::string_view text = {}) const;
    void clear() { rules_.clear(); }

private:
    void sort();
    std::vector<BinaryRule> rules_;
    bool sorted_ = false;
};

// 处理器约定（模板版，零间接开销）：
//   Slot H::primary();                                  // 初等式（含前缀一元/后缀链）
//   Slot H::binary(Slot lhs, const Token &op, Slot rhs);
// 迭代式优先级爬升：左结合 O(1) 栈深，右结合递归受 ParserBase 深度保护。
template <class H>
Slot parse_binary_pratt(H &h, const BinaryOpTable &table, u32 min_prec, ParserBase &p)
{
    Slot lhs = h.primary();
    for (;;) {
        const Token &op = p.peek();
        if (op.kind == TokenKind::Eof) break;
        const BinaryRule *rule = table.find(op.kind, op.text);
        if (!rule || rule->precedence < min_prec) break;
        Token op_tok = op;
        p.advance();
        const u32 next_min =
            rule->assoc == Assoc::Right ? rule->precedence : rule->precedence + 1;
        if (!p.enter()) break;
        Slot rhs = parse_binary_pratt(h, table, next_min, p);
        p.leave();
        lhs = h.binary(lhs, op_tok, rhs);
    }
    return lhs;
}

// std::function 版（便于运行期替换处理器）。
struct PrattFn {
    std::function<Slot()> primary;
    std::function<Slot(Slot, const Token &, Slot)> binary;
};

Slot parse_binary(PrattFn h, const BinaryOpTable &table, u32 min_prec, ParserBase &p);

}  // namespace octa::parse
