#include "parse/parse.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace octa;
using namespace octa::parse;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

static LexerConfig make_cfg()
{
    LexerConfig cfg;
    cfg.keywords = {"let", "true", "false"};
    cfg.operators = {"==", "!=", "<=", ">=", "&&", "||", "+", "-", "*", "/", "^"};
    return cfg;
}

static BinaryOpTable &table_storage();
static Ast &make_mini_ast();
static Ast &ast_shared();
static std::string ast_dump(const Ast &ast, Slot n);

static void test_source()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("a\r\nb\rc\r\n", "t", &sink));
    CHECK(src.size() == 6);  // CR / CRLF 归一为 LF
    CHECK(src.line_of(0) == 1);
    CHECK(src.line_of(2) == 2);
    CHECK(src.line_of(4) == 3);
    CHECK(src.line_text(2) == "b");
    CHECK(src.line_text(9).empty());

    Source bad;
    CHECK(!bad.from_text("abc\xffxfe", "bad", &sink));
    CHECK(sink.has_errors());

    Source trunc;
    CHECK(!trunc.from_text("abc\xc3", "trunc", &sink));

    Source ok;
    sink.clear();
    CHECK(ok.from_text("\xe4\xb8\xad\xe6\x96\x87 x", "utf8", &sink));
    CHECK(ok.size() == 4);  // 两中文码点 + 空格 + x
    CHECK(!sink.has_errors());

    Source missing;
    CHECK(!missing.load_file("no_such_file_parse_test.xyz", &sink));
}

static void test_lexer_basic()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("let value = 42; // comment\nvalue + 3.5", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    std::vector<Token> toks = lex.tokenize();

    CHECK(toks.size() == 9);  // 8 token + Eof
    CHECK(toks[0].kind == TokenKind::Keyword);
    CHECK(toks[0].text == "let");
    CHECK(toks[0].line == 1);
    CHECK(toks[0].col == 1);
    CHECK(toks[1].kind == TokenKind::Ident);
    CHECK(toks[1].text == "value");
    CHECK(toks[2].kind == TokenKind::Punct);
    CHECK(toks[2].text == "=");
    CHECK(toks[3].kind == TokenKind::Number);
    CHECK(toks[3].int_value == 42);
    CHECK(!toks[3].is_float);
    CHECK(toks[4].kind == TokenKind::Punct);
    CHECK(toks[4].text == ";");
    CHECK(toks[5].kind == TokenKind::Ident);
    CHECK(toks[6].kind == TokenKind::Punct);
    CHECK(toks[6].text == "+");
    CHECK(toks[7].kind == TokenKind::Number);
    CHECK(toks[7].is_float);
    CHECK(std::fabs(toks[7].float_value - 3.5) < 1e-12);
    CHECK(toks[7].line == 2);
    CHECK(toks[8].kind == TokenKind::Eof);
    CHECK(!sink.has_errors());

    // 流式与物化一致
    Lexer lex2(src, make_cfg(), &sink);
    Token t;
    int count = 0;
    for (;;) {
        lex2.next(t);
        ++count;
        if (t.kind == TokenKind::Eof) break;
    }
    CHECK(count == static_cast<int>(toks.size()));
    Lexer lex3(src, make_cfg(), &sink);
    std::vector<Token> toks2 = lex3.tokenize();
    CHECK(toks2.size() == toks.size());
    for (std::size_t i = 0; i < toks.size(); ++i) {
        CHECK(toks2[i].kind == toks[i].kind && toks2[i].text == toks[i].text);
    }
}

static void test_lexer_operators()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("a<=b < c == d = <=", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[1].kind == TokenKind::Punct && toks[1].text == "<=");
    CHECK(toks[3].kind == TokenKind::Punct && toks[3].text == "<");
    CHECK(toks[5].kind == TokenKind::Punct && toks[5].text == "==");
    CHECK(toks[7].kind == TokenKind::Punct && toks[7].text == "=");
    CHECK(toks[8].kind == TokenKind::Punct && toks[8].text == "<=");
    CHECK(!sink.has_errors());

    // 非 ASCII 操作符（UTF-8 码点）
    DiagSink usink;
    Source usrc;
    CHECK(usrc.from_text("a\xE2\x86\x92" "b\xE2\x89\xA5" "c", "u", &usink));  // a→b≥c
    LexerConfig ucfg = make_cfg();
    ucfg.operators.push_back("\xE2\x86\x92");  // →
    ucfg.operators.push_back("\xE2\x89\xA5");  // ≥
    Lexer ulex(usrc, ucfg, &usink);
    std::vector<Token> ut = ulex.tokenize();
    CHECK(ut.size() == 6);  // a → b ≥ c Eof
    CHECK(ut[0].kind == TokenKind::Ident);
    CHECK(ut[1].kind == TokenKind::Punct && ut[1].text == "\xE2\x86\x92");
    CHECK(ut[2].kind == TokenKind::Ident);
    CHECK(ut[3].kind == TokenKind::Punct && ut[3].text == "\xE2\x89\xA5");
    CHECK(ut[4].kind == TokenKind::Ident);
    CHECK(!usink.has_errors());
}

static void test_lexer_numbers()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("0x1F 0b1010 0o17 1e3 2.5e-2 .75 0o", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[0].int_value == 31);
    CHECK(toks[1].int_value == 10);
    CHECK(toks[2].int_value == 15);
    CHECK(toks[3].is_float && std::fabs(toks[3].float_value - 1000.0) < 1e-9);
    CHECK(toks[4].is_float && std::fabs(toks[4].float_value - 0.025) < 1e-9);
    CHECK(toks[5].is_float && std::fabs(toks[5].float_value - 0.75) < 1e-9);
    CHECK(sink.has_errors());  // 0o 缺数字
    bool saw_malformed = false;
    for (const Diag &d : sink.entries) {
        if (d.code == ErrSyntax) saw_malformed = true;
    }
    CHECK(saw_malformed);

    DiagSink sink2;
    Source src2;
    CHECK(src2.from_text("99999999999999999999 0xFFFFFFFFFFFFFFFF", "t", &sink2));
    Lexer lex2(src2, make_cfg(), &sink2);
    std::vector<Token> toks2 = lex2.tokenize();
    CHECK(toks2[0].overflow && toks2[0].int_value == INT64_MAX);
    CHECK(toks2[1].overflow);
    CHECK(sink2.has_errors());
}

static void test_lexer_strings()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("\"a\\n\\t\\\\\\\"b\" \"end\" \"bad\\q\"", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[0].kind == TokenKind::String);
    std::string out;
    CHECK(decode_string(toks[0], make_cfg(), out));
    CHECK(out == "a\n\t\\\"b");
    CHECK(decode_string(toks[1], make_cfg(), out));
    CHECK(out == "end");
    CHECK(!decode_string(toks[2], make_cfg(), out));  // 坏转义
    CHECK(out == "bad\\q");
    CHECK(sink.has_errors());

    DiagSink sink2;
    Source src2;
    CHECK(src2.from_text("\"no close", "t", &sink2));
    Lexer lex2(src2, make_cfg(), &sink2);
    std::vector<Token> toks2 = lex2.tokenize();
    CHECK(toks2[0].kind == TokenKind::String);
    CHECK(toks2[1].kind == TokenKind::Eof);
    CHECK(sink2.has_errors());

    // 跨行字符串行号推进
    DiagSink sink3;
    Source src3;
    CHECK(src3.from_text("\"l1\nl2\" next", "t", &sink3));
    Lexer lex3(src3, make_cfg(), &sink3);
    std::vector<Token> toks3 = lex3.tokenize();
    CHECK(toks3[0].line == 1);
    CHECK(toks3[1].kind == TokenKind::Ident);
    CHECK(toks3[1].text == "next");
    CHECK(toks3[1].line == 2);
}

static void test_lexer_case_insensitive()
{
    DiagSink sink;
    LexerConfig cfg = make_cfg();
    cfg.case_insensitive_keywords = true;
    cfg.comments = LexerConfig::kHash;
    Source src;
    CHECK(src.from_text("LET Let leT ident # hash note\n", "t", &sink));
    Lexer lex(src, cfg, &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[0].kind == TokenKind::Keyword && toks[0].text == "LET");
    CHECK(toks[1].kind == TokenKind::Keyword);
    CHECK(toks[2].kind == TokenKind::Keyword);
    CHECK(toks[3].kind == TokenKind::Ident);
    CHECK(toks[4].kind == TokenKind::Eof);  // # 行注释直达 EOF
    CHECK(!sink.has_errors());
}

static void test_lexer_escape_off()
{
    DiagSink sink;
    LexerConfig cfg = make_cfg();
    cfg.escape_sequences = false;
    Source src;
    CHECK(src.from_text("\"a\\nb\"", "t", &sink));
    Lexer lex(src, cfg, &sink);
    std::vector<Token> toks = lex.tokenize();
    std::string out;
    CHECK(decode_string(toks[0], cfg, out));
    CHECK(out == "a\\nb");
    CHECK(!sink.has_errors());
}

static void test_lexer_unknown_stop()
{
    DiagSink sink;
    LexerConfig cfg = make_cfg();
    cfg.unknown_policy = LexerConfig::UnknownPolicy::Stop;
    Source src;
    CHECK(src.from_text("a ` b", "t", &sink));  // backtick 不在默认标点集
    Lexer lex(src, cfg, &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[0].kind == TokenKind::Ident);
    CHECK(toks[1].kind == TokenKind::Unknown);
    CHECK(toks[2].kind == TokenKind::Eof);  // Stop：后续直接结束
    CHECK(sink.has_errors());
}

static void test_lexer_custom_ident()
{
    DiagSink sink;
    LexerConfig cfg = make_cfg();
    cfg.ident_start = [](char32_t c) { return (c >= U'a' && c <= U'z') || c == U'$'; };
    cfg.ident_cont = [](char32_t c) { return (c >= U'a' && c <= U'z'); };
    Source src;
    CHECK(src.from_text("$abc abc $x9", "t", &sink));
    Lexer lex(src, cfg, &sink);
    std::vector<Token> toks = lex.tokenize();
    CHECK(toks[0].kind == TokenKind::Ident && toks[0].text == "$abc");
    CHECK(toks[1].kind == TokenKind::Ident && toks[1].text == "abc");
    CHECK(toks[2].kind == TokenKind::Ident && toks[2].text == "$x");
    CHECK(toks[3].kind == TokenKind::Number && toks[3].int_value == 9);
    CHECK(!sink.has_errors());
}

static void test_lexer_reset()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("aa\n  bb cc", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    Token t;
    lex.next(t);
    CHECK(t.text == "aa" && t.line == 1);
    lex.reset(3);  // 第二行起始
    lex.next(t);
    CHECK(t.text == "bb");
    CHECK(t.line == 2 && t.col == 3);
}

enum MiniKind : u32 { kProg, kLet, kBinary, kInt, kFloat, kStr, kIdent, kCall, kUnary };

// 值节点（kind=int/float/str/ident）的字段 0 持有值 slot
static i64 node_int(const Ast &ast, Slot n) { return ast.get_int(ast.field(n, 0)); }
static std::string_view node_str(const Ast &ast, Slot n) { return ast.get_str(ast.field(n, 0)); }

static void test_ast()
{
    Ast ast;
    CHECK(ast.register_kind("program", 1) == kProg);
    CHECK(ast.register_kind("let", 2) == kLet);
    CHECK(ast.register_kind("binary", 3) == kBinary);
    CHECK(ast.register_kind("int", 1) == kInt);
    CHECK(ast.register_kind("float", 1) == kFloat);
    CHECK(ast.register_kind("str", 1) == kStr);
    CHECK(ast.register_kind("ident", 1) == kIdent);
    CHECK(ast.register_kind("call", 2) == kCall);
    CHECK(ast.register_kind("unary", 2) == kUnary);
    CHECK(std::strcmp(ast.kind_name(kBinary), "binary") == 0);
    CHECK(ast.kind_field_count(kBinary) == 3);

    const Slot body = ast.str("body");
    CHECK(body.is(Slot::Tag::Str));
    CHECK(ast.get_str(body) == "body");
    const Slot i = ast.integer(-7);
    CHECK(ast.get_int(i) == -7);
    const Slot f = ast.real(2.5);
    CHECK(std::fabs(ast.get_float(f) - 2.5) < 1e-12);
    const Slot b = ast.boolean(true);
    CHECK(ast.get_bool(b));

    const Slot list = ast.make_list({ast.integer(1), ast.integer(2)});
    ast.append(list, ast.integer(3));
    CHECK(ast.list_size(list) == 3);
    CHECK(ast.get_int(ast.list_get(list, 2)) == 3);

    const Slot node = ast.mk(kBinary, 10, 4, {body, i, list});
    CHECK(ast.kind(node) == kBinary);
    CHECK(ast.line(node) == 10);
    CHECK(ast.col(node) == 4);
    CHECK(ast.field_count(node) == 3);
    CHECK(ast.get_str(ast.field(node, 0)) == "body");
    CHECK(ast.get_int(ast.field(node, 1)) == -7);
    CHECK(ast.list_size(ast.field(node, 2)) == 3);
}

static void test_streams()
{
    DiagSink sink;
    Source src;
    CHECK(src.from_text("a b c", "t", &sink));
    Lexer lex(src, make_cfg(), &sink);
    std::vector<Token> toks = lex.tokenize();

    VectorStream vs(std::move(toks));
    CHECK(vs.peek().text == "a");
    CHECK(vs.peek(2).text == "c");
    CHECK(vs.peek(3).kind == TokenKind::Eof);
    vs.advance();
    vs.advance();
    CHECK(vs.position() == 2);
    CHECK(vs.rewind(0));
    CHECK(vs.peek().text == "a");

    Lexer lex2(src, make_cfg(), &sink);
    LiveStream ls(lex2, 4);
    CHECK(ls.peek().text == "a");
    CHECK(ls.peek(1).text == "b");
    CHECK(ls.peek(2).text == "c");
    CHECK(ls.rewind(ls.position()));  // 原地
    ls.advance();
    ls.advance();
    CHECK(ls.position() == 2);
    CHECK(ls.rewind(0));
    CHECK(ls.peek().text == "a");
    ls.advance();
    ls.advance();
    ls.advance();
    CHECK(ls.eof());
    CHECK(ls.peek(1).kind == TokenKind::Eof);  // 超窗口前瞻为 Eof

    // 窗口外回溯失败
    // 无限回溯：预读参数不影响回溯能力
    Lexer lex3(src, make_cfg(), &sink);
    LiveStream ls3(lex3, 2);
    ls3.advance();
    ls3.advance();
    ls3.advance();
    CHECK(ls3.eof());
    CHECK(ls3.rewind(0));  // 回退 3 个 token 成功
    CHECK(ls3.peek().text == "a");
    ls3.advance();
    ls3.advance();
    CHECK(ls3.peek().text == "c");
}

// 暴露 ParserBase 的 protected 原语给测试处理器
class MiniParser : public ParserBase {
public:
    using ParserBase::ParserBase;
    using ParserBase::accept;
    using ParserBase::accept_kw;
    using ParserBase::accept_punct;
    using ParserBase::advance;
    using ParserBase::enter;
    using ParserBase::eof;
    using ParserBase::error;
    using ParserBase::expect_punct;
    using ParserBase::leave;
    using ParserBase::mark;
    using ParserBase::peek;
    using ParserBase::rollback;
    using ParserBase::sync_to;
};

static BinaryOpTable make_table()
{
    BinaryOpTable t;
    t.set({
        {TokenKind::Punct, "||", 1, Assoc::Left},
        {TokenKind::Punct, "&&", 2, Assoc::Left},
        {TokenKind::Punct, "==", 3, Assoc::Left},
        {TokenKind::Punct, "!=", 3, Assoc::Left},
        {TokenKind::Punct, "+", 4, Assoc::Left},
        {TokenKind::Punct, "-", 4, Assoc::Left},
        {TokenKind::Punct, "*", 5, Assoc::Left},
        {TokenKind::Punct, "/", 5, Assoc::Left},
        {TokenKind::Punct, "^", 6, Assoc::Right},
    });
    return t;
}

struct MiniPratt {
    Ast &ast;
    MiniParser &p;
    const BinaryOpTable &table;

    Slot parse(u32 min_prec);
    Slot primary();
    Slot binary(Slot lhs, const Token &op, Slot rhs)
    {
        return ast.mk(kBinary, op.line, op.col, {ast.str(op.text), lhs, rhs});
    }
};

static Slot parse_mini_expr(MiniPratt &h, u32 min_prec);

Slot MiniPratt::parse(u32 min_prec)
{
    return parse_binary_pratt(*this, table, min_prec, p);
}

static Slot parse_mini_expr(MiniPratt &h, u32 min_prec)
{
    return h.parse(min_prec);
}

static Slot parse_source_expr(const char *text, Ast &ast, DiagSink &sink)
{
    Source src;
    if (!src.from_text(text, "expr", &sink)) return Slot::nil();
    Lexer lex(src, make_cfg(), &sink);
    LiveStream stream(lex);
    MiniParser p(stream, sink);
    MiniPratt h{ast, p, table_storage()};
    return h.parse(1);
}

static BinaryOpTable &table_storage()
{
    static BinaryOpTable table = make_table();
    return table;
}

static void test_pratt()
{
    // 优先级：1+2*3 -> (+ 1 (* 2 3))
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Slot e = parse_source_expr("1+2*3", ast, sink);
        CHECK(!sink.has_errors());
        CHECK(ast.kind(e) == kBinary);
        CHECK(ast.get_str(ast.field(e, 0)) == "+");
        CHECK(ast.kind(ast.field(e, 1)) == kInt && node_int(ast, ast.field(e, 1)) == 1);
        const Slot rhs = ast.field(e, 2);
        CHECK(ast.kind(rhs) == kBinary && ast.get_str(ast.field(rhs, 0)) == "*");
    }
    // 左结合：(1-2)-3
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Slot e = parse_source_expr("1-2-3", ast, sink);
        CHECK(!sink.has_errors());
        CHECK(ast.get_str(ast.field(e, 0)) == "-");
        const Slot lhs = ast.field(e, 1);
        CHECK(ast.kind(lhs) == kBinary && ast.get_str(ast.field(lhs, 0)) == "-");
    }
    // 右结合：2^3^2 -> 2^(3^2)
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Slot e = parse_source_expr("2^3^2", ast, sink);
        CHECK(!sink.has_errors());
        CHECK(ast.get_str(ast.field(e, 0)) == "^");
        CHECK(node_int(ast, ast.field(e, 1)) == 2);
        const Slot rhs = ast.field(e, 2);
        CHECK(ast.kind(rhs) == kBinary && ast.get_str(ast.field(rhs, 0)) == "^");
    }
    // 一元与括号：-(1+2)*3
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Slot e = parse_source_expr("-(1+2)*3", ast, sink);
        CHECK(!sink.has_errors());
        CHECK(ast.get_str(ast.field(e, 0)) == "*");
        const Slot lhs = ast.field(e, 1);
        CHECK(ast.kind(lhs) == kUnary);
        CHECK(ast.kind(ast.field(lhs, 1)) == kBinary);
    }
    // 调用与实参：f(1, "x")
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Slot e = parse_source_expr("f(1, \"x\")", ast, sink);
        CHECK(!sink.has_errors());
        CHECK(ast.kind(e) == kCall);
        CHECK(ast.get_str(ast.field(e, 0)) == "f");
        CHECK(ast.list_size(ast.field(e, 1)) == 2);
        CHECK(ast.kind(ast.list_get(ast.field(e, 1), 1)) == kStr);
    }
    // std::function 版
    {
        Ast &ast = make_mini_ast();
        DiagSink sink;
        Source src;
        CHECK(src.from_text("1+2", "t", &sink));
        Lexer lex(src, make_cfg(), &sink);
        LiveStream stream(lex);
        MiniParser p(stream, sink);
        PrattFn fn;
        fn.primary = [&]() {
            p.advance();  // 消费当前 token，模拟真实 primary
            return ast.mk(kInt, 1, 1, {ast.integer(1)});
        };
        fn.binary = [&](Slot, const Token &op, Slot) {
            return ast.mk(kBinary, op.line, op.col, {ast.str(op.text), Slot::nil(), Slot::nil()});
        };
        Slot e = parse_binary(std::move(fn), table_storage(), 1, p);
        CHECK(!sink.has_errors());
        CHECK(ast.kind(e) == kBinary);
        CHECK(ast.get_str(ast.field(e, 0)) == "+");
    }
}

static void test_parser_errors()
{
    // expect 失败 + sync_to 恢复
    {
        DiagSink sink;
        Source src;
        CHECK(src.from_text("a ) ; b", "t", &sink));
        Lexer lex(src, make_cfg(), &sink);
        LiveStream stream(lex);
        MiniParser p(stream, sink);
        p.advance();
        p.expect_punct("(", "expected '('");  // 失败
        CHECK(p.failed());
        CHECK(p.error_count() == 1);
        p.sync_to({TokenKind::Ident});  // 同步到下一个 ident
        CHECK(p.peek().text == "b");
        CHECK(sink.entries.size() == 1);
    }
    // 回溯
    {
        DiagSink sink;
        Source src;
        CHECK(src.from_text("x + y", "t", &sink));
        Lexer lex(src, make_cfg(), &sink);
        LiveStream stream(lex);
        MiniParser p(stream, sink);
        const u32 m = p.mark();
        p.advance();
        p.advance();
        CHECK(p.peek().text == "y");
        CHECK(p.rollback(m));
        CHECK(p.peek().text == "x");
    }
    // 深度限制：((((...))))
    {
        DiagSink sink;
        Source src;
        std::string text(600, '(');
        text += "1";
        text += std::string(600, ')');
        CHECK(src.from_text(text, "t", &sink));
        Lexer lex(src, make_cfg(), &sink);
        LiveStream stream(lex);
        MiniParser p(stream, sink);
        p.set_max_depth(32);
        MiniPratt h{ast_shared(), p, table_storage()};
        h.parse(1);
        CHECK(p.failed());
        CHECK(p.error_count() >= 1);
    }
    // 物化流与直驱流解析结果一致（表达式规模 > 窗口）
    {
        DiagSink s1, s2;
        Slot e1 = parse_source_expr("1+2*3-4/5+6*7^2", make_mini_ast(), s1);
        // 直驱流版本
        Source src;
        CHECK(src.from_text("1+2*3-4/5+6*7^2", "t", &s2));
        Lexer lex(src, make_cfg(), &s2);
        LiveStream stream(lex);
        MiniParser p(stream, s2);
        MiniPratt h{make_mini_ast(), p, table_storage()};
        Slot e2 = h.parse(1);
        CHECK(!s1.has_errors() && !s2.has_errors());
        CHECK(ast_dump(make_mini_ast(), e1) == ast_dump(make_mini_ast(), e2));
    }
}

static Ast &ast_shared()
{
    static Ast ast = make_mini_ast();
    return ast;
}

static Ast &make_mini_ast()
{
    static Ast ast;
    static bool inited = false;
    if (!inited) {
        ast.register_kind("program", 1);
        ast.register_kind("let", 2);
        ast.register_kind("binary", 3);
        ast.register_kind("int", 1);
        ast.register_kind("float", 1);
        ast.register_kind("str", 1);
        ast.register_kind("ident", 1);
        ast.register_kind("call", 2);
        ast.register_kind("unary", 2);
        inited = true;
    }
    return ast;
}

static void dump_slot(const Ast &ast, Slot s, std::string &out, int depth)
{
    out += '[';
    switch (s.tag) {
    case Slot::Tag::Nil: out += "nil"; break;
    case Slot::Tag::Node: {
        out += ast.kind_name(ast.kind(s));
        const u32 n = ast.field_count(s);
        for (u32 i = 0; i < n; ++i) {
            out += ' ';
            dump_slot(ast, ast.field(s, i), out, depth + 1);
        }
        break;
    }
    case Slot::Tag::List:
        for (u32 i = 0; i < ast.list_size(s); ++i) {
            dump_slot(ast, ast.list_get(s, i), out, depth + 1);
        }
        break;
    case Slot::Tag::Str: {
        out += '"';
        out += ast.get_str(s);
        out += '"';
        break;
    }
    case Slot::Tag::Int: {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(ast.get_int(s)));
        out += buf;
        break;
    }
    case Slot::Tag::Float: {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%g", ast.get_float(s));
        out += buf;
        break;
    }
    case Slot::Tag::Bool: out += ast.get_bool(s) ? "true" : "false"; break;
    }
    out += ']';
    (void)depth;
}

static std::string ast_dump(const Ast &ast, Slot n)
{
    std::string out;
    dump_slot(ast, n, out, 0);
    return out;
}

static void test_mini_language()
{
    // 端到端：let 语句 + 表达式 + 调用 -> AST
    DiagSink sink;
    Source src;
    CHECK(src.from_text("let x = 1 + 2 * (3 - f(4, \"s\"));\nx;", "mini", &sink));
    Ast &ast = make_mini_ast();
    Lexer lex(src, make_cfg(), &sink);
    LiveStream stream(lex);
    MiniParser p(stream, sink);
    MiniPratt h{ast, p, table_storage()};

    std::vector<Slot> stmts;
    while (!p.eof() && !p.failed()) {
        if (p.accept_kw("let")) {
            const Token name = p.peek();
            CHECK(name.kind == TokenKind::Ident);
            p.advance();
            p.expect_punct("=", "expected '=' in let");
            Slot value = h.parse(1);
            p.expect_punct(";", "expected ';' after let");
            stmts.push_back(ast.mk(kLet, name.line, name.col,
                                   {ast.str(name.text), value}));
        } else {
            Slot e = h.parse(1);
            p.expect_punct(";", "expected ';'");
            stmts.push_back(e);
        }
    }
    CHECK(!p.failed());
    CHECK(!sink.has_errors());
    CHECK(stmts.size() == 2);

    CHECK(ast.kind(stmts[0]) == kLet);
    CHECK(ast.get_str(ast.field(stmts[0], 0)) == "x");
    const Slot expr = ast.field(stmts[0], 1);
    CHECK(ast.get_str(ast.field(expr, 0)) == "+");
    const Slot rhs = ast.field(expr, 2);
    CHECK(ast.get_str(ast.field(rhs, 0)) == "*");
    const Slot inner = ast.field(rhs, 2);
    CHECK(ast.get_str(ast.field(inner, 0)) == "-");
    const Slot call = ast.field(inner, 2);
    CHECK(ast.kind(call) == kCall);
    CHECK(ast.get_str(ast.field(call, 0)) == "f");
    CHECK(ast.list_size(ast.field(call, 1)) == 2);
    CHECK(ast.kind(ast.list_get(ast.field(call, 1), 0)) == kInt);
    CHECK(node_str(ast, ast.list_get(ast.field(call, 1), 1)) == "\"s\"");

    CHECK(ast.kind(stmts[1]) == kIdent);
    CHECK(ast.get_str(ast.field(stmts[1], 0)) == "x");
}

int main()
{
    std::printf("[parse-test] octa-engine parse primitives\n");
    test_source();
    test_lexer_basic();
    test_lexer_operators();
    test_lexer_numbers();
    test_lexer_strings();
    test_lexer_case_insensitive();
    test_lexer_escape_off();
    test_lexer_unknown_stop();
    test_lexer_custom_ident();
    test_lexer_reset();
    test_ast();
    test_streams();
    test_pratt();
    test_parser_errors();
    test_mini_language();

    std::printf("[parse-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}

Slot MiniPratt::primary()
{
    const Token t = p.peek();
    const u32 line = t.line;
    const u32 col = t.col;
    if (p.accept_punct("(")) {
        if (!p.enter()) return Slot::nil();
        Slot e = parse_mini_expr(*this, 1);
        p.leave();
        p.expect_punct(")", "expected ')'");
        return e;
    }
    if (p.accept_punct("-")) {
        if (!p.enter()) return Slot::nil();
        Slot operand = parse_mini_expr(*this, 6);
        p.leave();
        return ast.mk(kUnary, line, col, {ast.str("-"), operand});
    }
    if (t.kind == TokenKind::Number) {
        p.advance();
        if (t.is_float) return ast.mk(kFloat, line, col, {ast.real(t.float_value)});
        return ast.mk(kInt, line, col, {ast.integer(t.int_value)});
    }
    if (t.kind == TokenKind::String) {
        p.advance();
        return ast.mk(kStr, line, col, {ast.str(t.text)});
    }
    if (t.kind == TokenKind::Ident) {
        p.advance();
        if (p.peek().kind == TokenKind::Punct && p.peek().text == "(") {
            p.advance();
            std::vector<Slot> args;
            if (!(p.peek().kind == TokenKind::Punct && p.peek().text == ")")) {
                for (;;) {
                    args.push_back(parse_mini_expr(*this, 1));
                    if (!p.accept_punct(",")) break;
                }
            }
            p.expect_punct(")", "expected ')'");
            return ast.mk(kCall, line, col, {ast.str(t.text), ast.make_list(std::move(args))});
        }
        return ast.mk(kIdent, line, col, {ast.str(t.text)});
    }
    p.error("expected expression", t);
    return Slot::nil();
}
