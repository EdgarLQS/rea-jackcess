#include "expression.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace rea_jackcess::detail {
namespace {

// ---- Tokenizer ----

enum class TokenKind {
    number,
    text,
    boolean,
    identifier,   // column reference or function name
    function,     // function call name (followed by '(')
    plus, minus, star, slash, amp,
    eq, ne, lt, gt, le, ge,
    andop, orop, notop, xorop,
    lparen, rparen, comma,
    null_value,
    end,
};

struct Token {
    TokenKind kind;
    std::string text;  // number literal text, decoded string, identifier/function name
};

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
std::string lower_str(std::string_view s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) r.push_back(lower(c));
    return r;
}
bool ieq(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
                                              [](char x, char y) { return lower(x) == lower(y); });
}

struct Tokenizer {
    std::string_view src;
    std::size_t pos = 0;

    [[noreturn]] void fail(const std::string& msg) {
        throw std::invalid_argument("Expression: " + msg + " in '" + std::string(src) + "'");
    }

    std::vector<Token> tokenize() {
        std::vector<Token> tokens;
        while (pos < src.size()) {
            const char c = src[pos];
            if (is_space(c)) { ++pos; continue; }
            if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && pos + 1 < src.size() &&
                                                               std::isdigit(static_cast<unsigned char>(src[pos + 1])))) {
                tokens.push_back(read_number());
                continue;
            }
            if (c == '"' || c == '\'') { tokens.push_back(read_text()); continue; }
            if (c == '[') { tokens.push_back(read_bracket()); continue; }
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
                tokens.push_back(read_word());
                continue;
            }
            switch (c) {
                case '+': tokens.push_back({TokenKind::plus, "+"}); ++pos; break;
                case '-': tokens.push_back({TokenKind::minus, "-"}); ++pos; break;
                case '*': tokens.push_back({TokenKind::star, "*"}); ++pos; break;
                case '/': tokens.push_back({TokenKind::slash, "/"}); ++pos; break;
                case '&': tokens.push_back({TokenKind::amp, "&"}); ++pos; break;
                case '=': tokens.push_back({TokenKind::eq, "="}); ++pos; break;
                case '(': tokens.push_back({TokenKind::lparen, "("}); ++pos; break;
                case ')': tokens.push_back({TokenKind::rparen, ")"}); ++pos; break;
                case ',': tokens.push_back({TokenKind::comma, ","}); ++pos; break;
                case '<':
                    if (pos + 1 < src.size() && src[pos + 1] == '>') { tokens.push_back({TokenKind::ne, "<>"}); pos += 2; }
                    else if (pos + 1 < src.size() && src[pos + 1] == '=') { tokens.push_back({TokenKind::le, "<="}); pos += 2; }
                    else { tokens.push_back({TokenKind::lt, "<"}); ++pos; }
                    break;
                case '>':
                    if (pos + 1 < src.size() && src[pos + 1] == '=') { tokens.push_back({TokenKind::ge, ">="}); pos += 2; }
                    else { tokens.push_back({TokenKind::gt, ">"}); ++pos; }
                    break;
                default: fail(std::string("unexpected character '") + c + "'");
            }
        }
        tokens.push_back({TokenKind::end, ""});
        return tokens;
    }

    Token read_number() {
        const std::size_t begin = pos;
        while (pos < src.size() && (std::isdigit(static_cast<unsigned char>(src[pos])) || src[pos] == '.' ||
                                    src[pos] == 'e' || src[pos] == 'E' ||
                                    ((src[pos] == '+' || src[pos] == '-') && pos > begin &&
                                     (src[pos - 1] == 'e' || src[pos - 1] == 'E')))) {
            ++pos;
        }
        return {TokenKind::number, std::string(src.substr(begin, pos - begin))};
    }

    Token read_text() {
        const char quote = src[pos++];
        std::string text;
        while (pos < src.size()) {
            if (src[pos] == quote) {
                if (pos + 1 < src.size() && src[pos + 1] == quote) { text.push_back(quote); pos += 2; continue; }
                ++pos;
                return {TokenKind::text, text};
            }
            text.push_back(src[pos++]);
        }
        fail("unterminated text literal");
    }

    Token read_bracket() {
        ++pos;
        std::string name;
        while (pos < src.size() && src[pos] != ']') name.push_back(src[pos++]);
        if (pos >= src.size()) fail("unterminated column reference");
        ++pos;
        return {TokenKind::identifier, name};
    }

    Token read_word() {
        const std::size_t begin = pos;
        while (pos < src.size() && (std::isalnum(static_cast<unsigned char>(src[pos])) || src[pos] == '_')) ++pos;
        const std::string word(src.substr(begin, pos - begin));
        const std::string key = lower_str(word);
        if (key == "and") return {TokenKind::andop, word};
        if (key == "or") return {TokenKind::orop, word};
        if (key == "xor") return {TokenKind::xorop, word};
        if (key == "not") return {TokenKind::notop, word};
        if (key == "true" || key == "yes") return {TokenKind::boolean, "true"};
        if (key == "false" || key == "no") return {TokenKind::boolean, "false"};
        if (key == "null") return {TokenKind::null_value, word};
        // A word immediately followed by '(' is a function call name.
        std::size_t look = pos;
        while (look < src.size() && is_space(src[look])) ++look;
        if (look < src.size() && src[look] == '(') return {TokenKind::function, word};
        return {TokenKind::identifier, word};
    }
};

// ---- Parser (recursive descent) ----

struct Node {
    enum class Kind {
        literal, column, null_value, unary_not, negate,
        add, sub, mul, div, concat, eq_, ne_, lt_, gt_, le_, ge_, and_, or_, xor_, func,
    } kind;
    std::string text;   // literal text / column name / function name
    TokenKind literal_kind = TokenKind::number;
    std::vector<Node> children;
};

struct Parser {
    std::vector<Token> tokens;
    std::size_t pos = 0;

    [[noreturn]] void fail(const std::string& msg) { throw std::invalid_argument("Expression: " + msg); }

    const Token& peek() const { return tokens[pos]; }
    bool accept(TokenKind k) {
        if (tokens[pos].kind == k) { ++pos; return true; }
        return false;
    }
    void expect(TokenKind k, const char* what) {
        if (!accept(k)) fail(std::string("expected ") + what);
    }

    Node parse() {
        Node n = parse_or();
        expect(TokenKind::end, "end of expression");
        return n;
    }

    Node binary(Node (Parser::*sub)(), TokenKind op, Node::Kind k) {
        Node left = (this->*sub)();
        while (accept(op)) {
            Node right = (this->*sub)();
            Node node;
            node.kind = k;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }

    Node parse_or() {
        Node left = parse_and();
        while (peek().kind == TokenKind::orop || peek().kind == TokenKind::xorop) {
            const bool is_xor = peek().kind == TokenKind::xorop;
            ++pos;
            Node right = parse_and();
            Node node;
            node.kind = is_xor ? Node::Kind::xor_ : Node::Kind::or_;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }
    Node parse_and() {
        Node left = parse_not();
        while (accept(TokenKind::andop)) {
            Node right = parse_not();
            Node node;
            node.kind = Node::Kind::and_;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }
    Node parse_not() {
        if (accept(TokenKind::notop)) {
            Node node;
            node.kind = Node::Kind::unary_not;
            node.children.push_back(parse_not());
            return node;
        }
        return parse_cmp();
    }
    Node parse_cmp() {
        Node left = parse_concat();
        while (true) {
            const TokenKind k = peek().kind;
            Node::Kind nk;
            switch (k) {
                case TokenKind::eq: nk = Node::Kind::eq_; break;
                case TokenKind::ne: nk = Node::Kind::ne_; break;
                case TokenKind::lt: nk = Node::Kind::lt_; break;
                case TokenKind::gt: nk = Node::Kind::gt_; break;
                case TokenKind::le: nk = Node::Kind::le_; break;
                case TokenKind::ge: nk = Node::Kind::ge_; break;
                default: return left;
            }
            ++pos;
            Node right = parse_concat();
            Node node;
            node.kind = nk;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
    }
    Node parse_concat() {
        Node left = parse_add();
        while (accept(TokenKind::amp)) {
            Node right = parse_add();
            Node node;
            node.kind = Node::Kind::concat;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }
    Node parse_add() {
        Node left = parse_mul();
        while (peek().kind == TokenKind::plus || peek().kind == TokenKind::minus) {
            const bool minus = peek().kind == TokenKind::minus;
            ++pos;
            Node right = parse_mul();
            Node node;
            node.kind = minus ? Node::Kind::sub : Node::Kind::add;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }
    Node parse_mul() {
        Node left = parse_unary();
        while (peek().kind == TokenKind::star || peek().kind == TokenKind::slash) {
            const bool div = peek().kind == TokenKind::slash;
            ++pos;
            Node right = parse_unary();
            Node node;
            node.kind = div ? Node::Kind::div : Node::Kind::mul;
            node.children.push_back(std::move(left));
            node.children.push_back(std::move(right));
            left = std::move(node);
        }
        return left;
    }
    Node parse_unary() {
        if (accept(TokenKind::minus)) {
            Node node;
            node.kind = Node::Kind::negate;
            node.children.push_back(parse_unary());
            return node;
        }
        if (accept(TokenKind::plus)) return parse_unary();
        return parse_primary();
    }
    Node parse_primary() {
        Node node;
        switch (peek().kind) {
            case TokenKind::number:
                node.kind = Node::Kind::literal;
                node.literal_kind = TokenKind::number;
                node.text = peek().text;
                ++pos;
                return node;
            case TokenKind::text:
                node.kind = Node::Kind::literal;
                node.literal_kind = TokenKind::text;
                node.text = peek().text;
                ++pos;
                return node;
            case TokenKind::boolean:
                node.kind = Node::Kind::literal;
                node.literal_kind = TokenKind::boolean;
                node.text = peek().text;
                ++pos;
                return node;
            case TokenKind::null_value:
                node.kind = Node::Kind::null_value;
                ++pos;
                return node;
            case TokenKind::identifier:
                node.kind = Node::Kind::column;
                node.text = peek().text;
                ++pos;
                return node;
            case TokenKind::lparen:
                ++pos;
                node = parse_or();
                expect(TokenKind::rparen, ")");
                return node;
            case TokenKind::function: {
                node.kind = Node::Kind::func;
                node.text = peek().text;
                ++pos;
                expect(TokenKind::lparen, "(");
                if (!accept(TokenKind::rparen)) {
                    do {
                        node.children.push_back(parse_or());
                    } while (accept(TokenKind::comma));
                    expect(TokenKind::rparen, ")");
                }
                return node;
            }
            default:
                fail("unexpected token");
        }
    }
};

// ---- Evaluator ----

bool is_numeric(const Value& v) {
    return std::holds_alternative<std::int8_t>(v) || std::holds_alternative<std::int16_t>(v) ||
           std::holds_alternative<std::int32_t>(v) || std::holds_alternative<std::int64_t>(v) ||
           std::holds_alternative<float>(v) || std::holds_alternative<double>(v) ||
           std::holds_alternative<DecimalValue>(v);
}
double to_double(const Value& v) {
    if (auto* b = std::get_if<bool>(&v)) return *b ? -1.0 : 0.0;
    if (auto* i = std::get_if<std::int8_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int16_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int32_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int64_t>(&v)) return static_cast<double>(*i);
    if (auto* f = std::get_if<float>(&v)) return *f;
    if (auto* d = std::get_if<double>(&v)) return *d;
    if (auto* d = std::get_if<DecimalValue>(&v)) {
        double out = 0;
        std::from_chars(d->text.data(), d->text.data() + d->text.size(), out);
        return out;
    }
    if (auto* s = std::get_if<std::string>(&v)) {
        double out = 0;
        const auto r = std::from_chars(s->data(), s->data() + s->size(), out);
        if (r.ec == std::errc{}) return out;
    }
    throw std::invalid_argument("Expression: value is not numeric");
}
bool is_integral(const Value& v) {
    return std::holds_alternative<std::int8_t>(v) || std::holds_alternative<std::int16_t>(v) ||
           std::holds_alternative<std::int32_t>(v) || std::holds_alternative<std::int64_t>(v);
}
std::string to_text(const Value& v) {
    if (auto* s = std::get_if<std::string>(&v)) return *s;
    if (auto* m = std::get_if<MemoValue>(&v)) return m->text;
    if (auto* b = std::get_if<bool>(&v)) return *b ? "True" : "False";
    if (std::holds_alternative<std::monostate>(v)) return "";
    if (auto* d = std::get_if<DecimalValue>(&v)) return d->text;
    if (is_numeric(v)) {
        double d = to_double(v);
        if (d == std::floor(d) && std::abs(d) < 1e15) return std::to_string(static_cast<std::int64_t>(d));
        return std::to_string(d);
    }
    throw std::invalid_argument("Expression: value cannot be converted to text");
}
bool truthy(const Value& v) {
    if (std::holds_alternative<std::monostate>(v)) return false;
    if (auto* b = std::get_if<bool>(&v)) return *b;
    if (is_numeric(v)) return to_double(v) != 0;
    return false;
}
// Access treats True as -1 and False as 0 when a boolean is coerced to a number.
Value bool_value(bool b) { return b; }

class Evaluator {
public:
    Evaluator(const ColumnValueResolver& resolve, std::string_view now)
        : resolve_(resolve), now_(now) {}

    Value eval(const Node& n) {
        switch (n.kind) {
            case Node::Kind::null_value: return std::monostate{};
            case Node::Kind::literal: return literal(n);
            case Node::Kind::column:
                if (!resolve_) throw std::invalid_argument("Expression: column reference is not resolvable here");
                return resolve_(n.text);
            case Node::Kind::unary_not: return bool_value(!truthy(eval(n.children[0])));
            case Node::Kind::negate: {
                const Value v = eval(n.children[0]);
                if (std::holds_alternative<std::monostate>(v)) return v;
                return numeric(-to_double(v), is_integral(v), v);
            }
            case Node::Kind::concat: {
                const Value l = eval(n.children[0]);
                const Value r = eval(n.children[1]);
                if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
                    return std::monostate{};
                return to_text(l) + to_text(r);
            }
            case Node::Kind::add: return arithmetic(n, true);
            case Node::Kind::sub: return arithmetic(n, false);
            case Node::Kind::mul: return multiply(n);
            case Node::Kind::div: return divide(n);
            case Node::Kind::eq_: return compare(n, 0);
            case Node::Kind::ne_: return compare(n, 1);
            case Node::Kind::lt_: return compare(n, -1);
            case Node::Kind::gt_: return compare(n, 1);
            case Node::Kind::le_: return compare(n, -2);
            case Node::Kind::ge_: return compare(n, 2);
            case Node::Kind::and_: {
                const Value l = eval(n.children[0]);
                if (!std::holds_alternative<std::monostate>(l) && !truthy(l)) return bool_value(false);
                const Value r = eval(n.children[1]);
                if (!std::holds_alternative<std::monostate>(r) && !truthy(r)) return bool_value(false);
                if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
                    return std::monostate{};
                return bool_value(true);
            }
            case Node::Kind::or_: {
                const Value l = eval(n.children[0]);
                if (truthy(l)) return bool_value(true);
                const Value r = eval(n.children[1]);
                if (truthy(r)) return bool_value(true);
                if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
                    return std::monostate{};
                return bool_value(false);
            }
            case Node::Kind::xor_:
                return bool_value(truthy(eval(n.children[0])) != truthy(eval(n.children[1])));
            case Node::Kind::func: return call_function(n);
        }
        throw std::invalid_argument("Expression: unknown node");
    }

private:
    const ColumnValueResolver& resolve_;
    std::string_view now_;

    Value literal(const Node& n) {
        if (n.literal_kind == TokenKind::boolean) return n.text == "true";
        if (n.literal_kind == TokenKind::text) return n.text;
        double d = 0;
        const auto r = std::from_chars(n.text.data(), n.text.data() + n.text.size(), d,
                                       std::chars_format::general);
        if (r.ec != std::errc{}) throw std::invalid_argument("Expression: invalid number '" + n.text + "'");
        if (d == std::floor(d) && std::abs(d) < 2147483648.0) return static_cast<std::int32_t>(d);
        return d;
    }

    // Keeps integral operands integral when the result is a whole number, matching Access.
    static Value numeric(double d, bool integral, const Value&) {
        if (integral && d == std::floor(d) && std::abs(d) < 9.2e18) return static_cast<std::int64_t>(d);
        return d;
    }

    Value arithmetic(const Node& n, bool add) {
        const Value l = eval(n.children[0]);
        const Value r = eval(n.children[1]);
        if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
            return std::monostate{};
        const double result = add ? to_double(l) + to_double(r) : to_double(l) - to_double(r);
        return numeric(result, is_integral(l) && is_integral(r), l);
    }
    Value multiply(const Node& n) {
        const Value l = eval(n.children[0]);
        const Value r = eval(n.children[1]);
        if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
            return std::monostate{};
        return numeric(to_double(l) * to_double(r), is_integral(l) && is_integral(r), l);
    }
    Value divide(const Node& n) {
        const Value l = eval(n.children[0]);
        const Value r = eval(n.children[1]);
        if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
            return std::monostate{};
        const double divisor = to_double(r);
        if (divisor == 0) throw std::invalid_argument("Expression: division by zero");
        return to_double(l) / divisor;
    }
    // `direction`: 0 for equality tests, +/-1 for ordering, -2/+2 include equal (le/ge).
    Value compare(const Node& n, int direction) {
        const Value l = eval(n.children[0]);
        const Value r = eval(n.children[1]);
        if (std::holds_alternative<std::monostate>(l) || std::holds_alternative<std::monostate>(r))
            return std::monostate{};
        int order = 0;
        if (is_numeric(l) && is_numeric(r)) {
            const double a = to_double(l);
            const double b = to_double(r);
            order = a < b ? -1 : (a > b ? 1 : 0);
        } else if ((std::holds_alternative<std::string>(l) || std::holds_alternative<MemoValue>(l)) &&
                   (std::holds_alternative<std::string>(r) || std::holds_alternative<MemoValue>(r))) {
            const int c = to_text(l).compare(to_text(r));
            order = c < 0 ? -1 : (c > 0 ? 1 : 0);
        } else if (std::holds_alternative<bool>(l) || std::holds_alternative<bool>(r)) {
            const int a = truthy(l) ? 1 : 0;
            const int b = truthy(r) ? 1 : 0;
            order = a < b ? -1 : (a > b ? 1 : 0);
        } else {
            throw std::invalid_argument("Expression: values are not comparable");
        }
        switch (direction) {
            case 0: return bool_value(order == 0);
            case 1: return bool_value(order == 1);
            case -1: return bool_value(order == -1);
            case 2: return bool_value(order >= 0);
            case -2: return bool_value(order <= 0);
        }
        return bool_value(false);
    }

    Value call_function(const Node& n) {
        const std::string name = lower_str(n.text);
        auto arg = [&](std::size_t i) { return eval(n.children.at(i)); };
        if (name == "iif") {
            if (n.children.size() != 3) throw std::invalid_argument("Expression: IIf needs 3 arguments");
            const Value cond = eval(n.children[0]);
            return truthy(cond) ? eval(n.children[1]) : eval(n.children[2]);
        }
        if (name == "nz") {
            if (n.children.size() < 1 || n.children.size() > 2)
                throw std::invalid_argument("Expression: Nz needs 1 or 2 arguments");
            const Value v = arg(0);
            if (!std::holds_alternative<std::monostate>(v)) return v;
            return n.children.size() == 2 ? arg(1) : Value{std::int32_t{0}};
        }
        if (name == "isnull") {
            if (n.children.size() != 1) throw std::invalid_argument("Expression: IsNull needs 1 argument");
            return bool_value(std::holds_alternative<std::monostate>(arg(0)));
        }
        if (name == "ucase" || name == "lcase" || name == "trim") {
            if (n.children.size() != 1) throw std::invalid_argument("Expression: " + n.text + " needs 1 argument");
            const Value v = arg(0);
            if (std::holds_alternative<std::monostate>(v)) return v;
            std::string s = to_text(v);
            if (name == "ucase") {
                for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            } else if (name == "lcase") {
                for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            } else {
                const auto first = s.find_first_not_of(" \t\r\n");
                const auto last = s.find_last_not_of(" \t\r\n");
                s = first == std::string::npos ? std::string{} : s.substr(first, last - first + 1);
            }
            return s;
        }
        if (name == "len") {
            if (n.children.size() != 1) throw std::invalid_argument("Expression: Len needs 1 argument");
            const Value v = arg(0);
            if (std::holds_alternative<std::monostate>(v)) return std::monostate{};
            return static_cast<std::int32_t>(to_text(v).size());
        }
        if (name == "now" || name == "date") {
            if (!n.children.empty()) throw std::invalid_argument("Expression: " + n.text + " takes no arguments");
            if (now_.empty()) throw std::invalid_argument("Expression: no clock available for " + n.text);
            std::string value(now_);
            if (name == "date") {
                const auto t = value.find('T');
                if (t != std::string::npos) value.erase(t);
            }
            return DateTimeValue{std::move(value)};
        }
        throw std::invalid_argument("Expression: unsupported function '" + n.text + "'");
    }
};

}  // namespace

Value evaluate_expression(std::string_view expression, const ColumnValueResolver& resolve,
                          std::string_view now_iso8601) {
    std::string_view text = expression;
    // Trim surrounding whitespace and a leading Access '=' marker.
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!text.empty() && ws(text.front())) text.remove_prefix(1);
    while (!text.empty() && ws(text.back())) text.remove_suffix(1);
    if (!text.empty() && text.front() == '=') {
        text.remove_prefix(1);
        while (!text.empty() && ws(text.front())) text.remove_prefix(1);
    }
    if (text.empty()) return std::monostate{};
    Tokenizer tokenizer{text};
    Parser parser{tokenizer.tokenize()};
    Node tree = parser.parse();
    Evaluator evaluator(resolve, now_iso8601);
    return evaluator.eval(tree);
}

}  // namespace rea_jackcess::detail
