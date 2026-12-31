#include "parse/parse.h"

#include <algorithm>

namespace octa::parse {

// ---------------------------------------------------------------- Ast
u32 Ast::register_kind(std::string_view name, u32 field_count)
{
    kind_names_.push_back(std::string(name));
    kind_fields_.push_back(field_count);
    return static_cast<u32>(kind_names_.size() - 1);
}

const char *Ast::kind_name(u32 kind) const
{
    return kind < kind_names_.size() ? kind_names_[kind].c_str() : "?";
}

u32 Ast::kind_field_count(u32 kind) const
{
    return kind < kind_fields_.size() ? kind_fields_[kind] : 0;
}

Slot Ast::mk(u32 kind, u32 line, u32 col, const std::vector<Slot> &fields)
{
    assert(kind < kind_fields_.size() && "kind not registered");
    assert(fields.size() == kind_fields_[kind] && "field count mismatch");
    NodeRec rec;
    rec.kind = kind;
    rec.line = line;
    rec.col = col;
    rec.field_start = static_cast<u32>(field_pool_.size());
    rec.field_count = static_cast<u32>(fields.size());
    field_pool_.insert(field_pool_.end(), fields.begin(), fields.end());
    nodes_.push_back(rec);
    return Slot::node(static_cast<u32>(nodes_.size() - 1));
}

Slot Ast::mk(u32 kind, u32 line, u32 col, std::initializer_list<Slot> fields)
{
    return mk(kind, line, col, std::vector<Slot>(fields));
}

Slot Ast::make_list(std::vector<Slot> items)
{
    lists_.push_back(std::move(items));
    return Slot::list(static_cast<u32>(lists_.size() - 1));
}

void Ast::append(Slot list, Slot item)
{
    assert(list.is(Slot::Tag::List) && list.index < lists_.size());
    lists_[list.index].push_back(item);
}

Slot Ast::str(std::string_view s)
{
    str_pool_.push_back(std::string(s));
    return Slot::str(static_cast<u32>(str_pool_.size() - 1));
}

Slot Ast::integer(i64 v)
{
    int_pool_.push_back(v);
    return Slot::integer(static_cast<u32>(int_pool_.size() - 1));
}

Slot Ast::real(f64 v)
{
    float_pool_.push_back(v);
    return Slot::real(static_cast<u32>(float_pool_.size() - 1));
}

Slot Ast::boolean(bool v)
{
    bool_pool_.push_back(v);
    return Slot::boolean(static_cast<u32>(bool_pool_.size() - 1));
}

u32 Ast::kind(Slot n) const
{
    assert(n.is(Slot::Tag::Node) && n.index < nodes_.size());
    return nodes_[n.index].kind;
}

u32 Ast::line(Slot n) const
{
    assert(n.is(Slot::Tag::Node) && n.index < nodes_.size());
    return nodes_[n.index].line;
}

u32 Ast::col(Slot n) const
{
    assert(n.is(Slot::Tag::Node) && n.index < nodes_.size());
    return nodes_[n.index].col;
}

u32 Ast::field_count(Slot n) const
{
    assert(n.is(Slot::Tag::Node) && n.index < nodes_.size());
    return nodes_[n.index].field_count;
}

Slot Ast::field(Slot n, u32 i) const
{
    assert(n.is(Slot::Tag::Node) && n.index < nodes_.size());
    const NodeRec &rec = nodes_[n.index];
    assert(i < rec.field_count);
    return field_pool_[rec.field_start + i];
}

u32 Ast::list_size(Slot l) const
{
    assert(l.is(Slot::Tag::List) && l.index < lists_.size());
    return static_cast<u32>(lists_[l.index].size());
}

Slot Ast::list_get(Slot l, u32 i) const
{
    assert(l.is(Slot::Tag::List) && l.index < lists_.size());
    const auto &items = lists_[l.index];
    assert(i < items.size());
    return items[i];
}

std::string_view Ast::get_str(Slot s) const
{
    assert(s.is(Slot::Tag::Str) && s.index < str_pool_.size());
    return str_pool_[s.index];
}

i64 Ast::get_int(Slot s) const
{
    assert(s.is(Slot::Tag::Int) && s.index < int_pool_.size());
    return int_pool_[s.index];
}

f64 Ast::get_float(Slot s) const
{
    assert(s.is(Slot::Tag::Float) && s.index < float_pool_.size());
    return float_pool_[s.index];
}

bool Ast::get_bool(Slot s) const
{
    assert(s.is(Slot::Tag::Bool) && s.index < bool_pool_.size());
    return bool_pool_[s.index];
}

// ---------------------------------------------------------------- VectorStream
const Token &VectorStream::peek(u32 ahead)
{
    const u32 i = pos_ + ahead;
    if (i >= tokens_.size()) {
        static const Token eof_token{};
        return eof_token;
    }
    return tokens_[i];
}

void VectorStream::advance()
{
    if (pos_ < tokens_.size()) ++pos_;
}

bool VectorStream::rewind(u32 pos)
{
    if (pos > tokens_.size()) return false;
    pos_ = pos;
    return true;
}

bool VectorStream::eof()
{
    return pos_ >= tokens_.size() || tokens_[pos_].kind == TokenKind::Eof;
}

// ---------------------------------------------------------------- LiveStream
void LiveStream::ensure(u32 ahead)
{
    const u32 want = abs_ + ahead + 1;
    while (buf_.size() < want && !saw_eof_) {
        Token t;
        lexer_.next(t);
        saw_eof_ = t.kind == TokenKind::Eof;
        buf_.push_back(std::move(t));
    }
}

const Token &LiveStream::peek(u32 ahead)
{
    ensure(ahead);
    const u32 idx = abs_ + ahead;
    return idx < buf_.size() ? buf_[idx] : buf_.back();
}

void LiveStream::advance()
{
    if (eof()) return;
    ++abs_;
    ensure(0);
}

bool LiveStream::rewind(u32 pos)
{
    if (pos > abs_) return false;
    abs_ = pos;
    return true;
}

bool LiveStream::eof()
{
    return peek(0).kind == TokenKind::Eof;
}

// ---------------------------------------------------------------- ParserBase
bool ParserBase::accept(TokenKind k, Token *out)
{
    if (peek().kind != k) return false;
    if (out) *out = peek();
    advance();
    return true;
}

bool ParserBase::accept_punct(std::string_view s, Token *out)
{
    const Token &t = peek();
    if (t.kind != TokenKind::Punct || t.text != s) return false;
    if (out) *out = t;
    advance();
    return true;
}

bool ParserBase::accept_kw(std::string_view s, Token *out)
{
    const Token &t = peek();
    if (t.kind != TokenKind::Keyword || t.text != s) return false;
    if (out) *out = t;
    advance();
    return true;
}

const Token &ParserBase::expect(TokenKind k, const char *what)
{
    const Token &t = peek();
    if (t.kind == k) {
        advance();
        return t;
    }
    error(what, t);
    return t;
}

const Token &ParserBase::expect_punct(std::string_view s, const char *what)
{
    const Token &t = peek();
    if (t.kind == TokenKind::Punct && t.text == s) {
        advance();
        return t;
    }
    error(what, t);
    return t;
}

const Token &ParserBase::expect_kw(std::string_view s, const char *what)
{
    const Token &t = peek();
    if (t.kind == TokenKind::Keyword && t.text == s) {
        advance();
        return t;
    }
    error(what, t);
    return t;
}

const Token &ParserBase::expect_ident(const char *what)
{
    const Token &t = peek();
    if (t.kind == TokenKind::Ident) {
        advance();
        return t;
    }
    error(what, t);
    return t;
}

void ParserBase::error(const char *msg, const Token &at)
{
    failed_ = true;
    ++errors_;
    Diag d;
    d.level = DiagLevel::Error;
    d.code = ErrSyntax;
    d.line = at.line;
    d.col = at.col;
    d.message = msg;
    diag_.push(std::move(d));
}

void ParserBase::sync_to(std::initializer_list<TokenKind> kinds)
{
    while (!eof()) {
        const TokenKind k = peek().kind;
        if (k == TokenKind::Eof) break;
        bool found = false;
        for (TokenKind want : kinds) {
            if (k == want) {
                found = true;
                break;
            }
        }
        if (found) return;
        advance();
    }
}

bool ParserBase::enter()
{
    if (depth_ >= max_depth_) {
        error("expression nested too deeply", peek());
        return false;
    }
    ++depth_;
    return true;
}

void ParserBase::leave()
{
    if (depth_ > 0) --depth_;
}

// ---------------------------------------------------------------- Pratt 引擎
void BinaryOpTable::sort()
{
    if (sorted_) return;
    std::sort(rules_.begin(), rules_.end(), [](const BinaryRule &a, const BinaryRule &b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.text < b.text;
    });
    sorted_ = true;
}

void BinaryOpTable::set(std::vector<BinaryRule> rules)
{
    rules_ = std::move(rules);
    sorted_ = false;
    sort();
}

void BinaryOpTable::add(const BinaryRule &rule)
{
    rules_.push_back(rule);
    sorted_ = false;
}

const BinaryRule *BinaryOpTable::find(TokenKind k, std::string_view text) const
{
    auto it = std::lower_bound(rules_.begin(), rules_.end(), std::make_pair(k, text),
                               [](const BinaryRule &r, const std::pair<TokenKind, std::string_view> &key) {
                                   if (r.kind != key.first) return r.kind < key.first;
                                   return r.text < key.second;
                               });
    if (it != rules_.end() && it->kind == k && it->text == text) return &*it;
    return nullptr;
}

namespace {
struct FnAdapter {
    PrattFn fn;
    Slot primary() { return fn.primary(); }
    Slot binary(Slot lhs, const Token &op, Slot rhs) { return fn.binary(lhs, op, rhs); }
};
}  // namespace

Slot parse_binary(PrattFn h, const BinaryOpTable &table, u32 min_prec, ParserBase &p)
{
    FnAdapter adapter{std::move(h)};
    return parse_binary_pratt(adapter, table, min_prec, p);
}

}  // namespace octa::parse
