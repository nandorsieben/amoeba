// Independent verifier for RV2 freestyle proof DAGs and sparse proof trees.
// Build with GCC and C++17:
//   mkdir -p bin
//   g++ -O3 -std=c++17 go-moku_verifier.cpp -o bin/go-moku_verifier
#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
constexpr int side = 15;
constexpr int squares = side * side;
using Mask = std::bitset<squares>;
using Clock = std::chrono::steady_clock;

struct Invalid : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void check_time(Clock::time_point deadline,
                const char* reason = "Complete proof check time limit reached") {
    if (Clock::now() >= deadline) throw Invalid(reason);
}

// A flat, typed view of the JSON. Subtrees occupy contiguous token ranges.
class Json {
public:
    struct Token {
        char kind;
        std::string_view value;
        int next;
        int count;
    };

    Json(std::string_view input, Clock::time_point deadline)
        : input(input), deadline(deadline) {
        parse(0);
        whitespace();
        if (cursor != input.size()) bad();
    }

    const Token& operator[](int i) const { return tokens.at(i); }

    int member(int object, std::string_view name, bool required = true) const {
        if ((*this)[object].kind != '{') bad();
        int found = -1;
        for (int i = object + 1; i < (*this)[object].next;) {
            int value = i + 1;
            if (equals(i, name)) {
                if (found != -1) bad();
                found = value;
            }
            i = (*this)[value].next;
        }
        if (required && found == -1) bad();
        return found;
    }

    bool equals(int i, std::string_view expected) const {
        const auto& token = (*this)[i];
        if (token.kind != '"') return false;
        if (token.value == expected) return true;
        return token.value.find('\\') != token.value.npos && string(i) == expected;
    }

    std::string string(int i) const {
        if ((*this)[i].kind != '"') bad();
        auto raw = (*this)[i].value;
        if (raw.find('\\') == raw.npos) return std::string(raw);
        std::string result;
        for (std::size_t j = 0; j < raw.size(); ++j) {
            char c = raw[j];
            if (c == '\\') {
                c = raw[++j];
                switch (c) {
                case 'u': {
                    int code = 0;
                    for (int k = 0; k < 4; ++k) code = 16 * code + hex(raw[++j]);
                    // Schema labels and coordinates are ASCII.
                    c = code <= 127 ? static_cast<char>(code) : '\x7f';
                    break;
                }
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                }
            }
            result += c;
        }
        return result;
    }

    int integer(int i, const char* reason) const {
        const auto& token = (*this)[i];
        int number = 0;
        if (token.kind != '#') throw Invalid(reason);
        const char* end = token.value.data() + token.value.size();
        auto parsed = std::from_chars(token.value.data(), end, number);
        if (parsed.ec != std::errc{} || parsed.ptr != end) throw Invalid(reason);
        return number;
    }

private:
    std::string_view input;
    Clock::time_point deadline;
    std::size_t cursor = 0;
    std::vector<Token> tokens;

    [[noreturn]] static void bad() { throw Invalid("Invalid proof JSON or schema"); }
    char peek() const { return cursor < input.size() ? input[cursor] : '\0'; }
    bool take(char c) {
        if (peek() != c) return false;
        ++cursor;
        return true;
    }
    void expect(char c) {
        if (!take(c)) bad();
    }
    void whitespace() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r') ++cursor;
    }
    static int hex(char c) {
        if ('0' <= c && c <= '9') return c - '0';
        if ('a' <= c && c <= 'f') return c - 'a' + 10;
        if ('A' <= c && c <= 'F') return c - 'A' + 10;
        bad();
    }
    void digits() {
        if (peek() < '0' || peek() > '9') bad();
        do { ++cursor; } while ('0' <= peek() && peek() <= '9');
    }
    std::string_view scan_string() {
        expect('"');
        std::size_t start = cursor;
        while (peek() != '"') {
            if (static_cast<unsigned char>(peek()) < 32) bad();
            if (take('\\')) {
                if (take('u')) {
                    for (int i = 0; i < 4; ++i) {
                        hex(peek());
                        ++cursor;
                    }
                } else {
                    if (std::string_view("\"\\/bfnrt").find(peek()) == std::string_view::npos) bad();
                    ++cursor;
                }
            } else {
                ++cursor;
            }
        }
        auto value = input.substr(start, cursor - start);
        ++cursor;
        return value;
    }
    void parse(int depth) {
        // A sparse proof ply nests an object, an edge list, and an edge pair.
        if (depth > 3*squares + 16) bad();
        if (tokens.size() % 4096 == 0) check_time(deadline);
        whitespace();
        int index = static_cast<int>(tokens.size());
        char kind = peek();
        tokens.push_back({kind, {}, 0, 0});
        std::string_view value;
        int count = 0;
        if (kind == '{' || kind == '[') {
            ++cursor;
            char end = kind == '{' ? '}' : ']';
            whitespace();
            if (!take(end)) {
                do {
                    whitespace();
                    if (kind == '{') {
                        auto key = scan_string();
                        int next = static_cast<int>(tokens.size()) + 1;
                        tokens.push_back({'"', key, next, 0});
                        whitespace();
                        expect(':');
                    }
                    parse(depth+1);
                    ++count;
                    whitespace();
                } while (take(','));
                expect(end);
            }
        } else if (kind == '"') {
            value = scan_string();
        } else if (kind == 'n' || kind == 't' || kind == 'f') {
            std::string_view literal = kind == 'n' ? "null" : (kind == 't' ? "true" : "false");
            if (input.substr(cursor, literal.size()) != literal) bad();
            cursor += literal.size();
        } else {
            kind = '#';
            std::size_t start = cursor;
            take('-');
            if (!take('0')) digits();
            if (take('.')) digits();
            if (take('e') || take('E')) {
                if (!take('+')) take('-');
                digits();
            }
            value = input.substr(start, cursor - start);
        }
        tokens[index] = {kind, value, static_cast<int>(tokens.size()), count};
    }
};

struct Geometry {
    struct Incident { int window; unsigned bit; };
    std::array<std::vector<Incident>, squares> through;
    std::vector<std::array<int, 5>> windows;

    Geometry() {
        constexpr int directions[][2] = {{1,0}, {0,1}, {1,1}, {1,-1}};
        for (int x = 0; x < side; ++x) {
            for (int y = 0; y < side; ++y) {
                for (auto& direction : directions) {
                    int dx = direction[0], dy = direction[1];
                    int last_x = x + 4*dx, last_y = y + 4*dy;
                    if (last_x >= side || last_y < 0 || last_y >= side) continue;
                    std::array<int, 5> line;
                    for (int i = 0; i < 5; ++i) {
                        line[i] = (x+i*dx) * side + y+i*dy;
                        through[line[i]].push_back({static_cast<int>(windows.size()), 1u << i});
                    }
                    windows.push_back(line);
                }
            }
        }
    }
};
const Geometry geometry;

template<bool track_threats = false>
class Board {
public:
    std::array<Mask, 2> stones;
    std::array<int, 2> complete{};
    std::array<int, 2> immediate{};

    Mask empty() const { return ~(stones[0] | stones[1]); }
    const Mask& wins(int player) const { return winning_squares[player]; }
    const Mask& threats(int player) const { return threat_squares[player]; }

    bool wins_at(int move, int player) const {
        for (auto [window, bit] : geometry.through[move]) {
            const auto& count = counts[window];
            if (count[player] == 4 && count[1-player] == 0) return true;
        }
        return false;
    }

    void change(int move, int player, bool place) {
        stones[player].set(move, place);
        int direction = place ? 1 : -1;
        for (auto [window, bit] : geometry.through[move]) {
            auto& count = counts[window];
            update(window, count, -1);
            if constexpr (track_threats) occupied[window] ^= bit;
            count[player] += direction;
            update(window, count, 1);
        }
    }

private:
    std::vector<std::array<unsigned char, 2>> counts =
        std::vector<std::array<unsigned char, 2>>(geometry.windows.size());
    std::vector<unsigned char> occupied =
        std::vector<unsigned char>(track_threats ? geometry.windows.size() : 0);
    std::array<Mask, 2> winning_squares, threat_squares;
    std::array<std::array<unsigned char, squares>, 2> win_counts{}, threat_counts{};

    void update(int window, const std::array<unsigned char, 2>& count, int direction) {
        for (int player = 0; player < 2; ++player) {
            if (count[player] == 5) complete[player] += direction;
            if (count[player] == 4 && count[1-player] == 0) immediate[player] += direction;
            if constexpr (track_threats) {
                if (count[1-player] || (count[player] != 3 && count[player] != 4)) continue;
                bool win = count[player] == 4;
                auto& by_square = win ? win_counts[player] : threat_counts[player];
                auto& moves = win ? winning_squares[player] : threat_squares[player];
                unsigned holes = 31u ^ occupied[window];
                for (int i = 0; i < 5; ++i) {
                    if (!(holes & (1u << i))) continue;
                    int gap = geometry.windows[window][i];
                    by_square[gap] += direction;
                    moves.set(gap, by_square[gap] != 0);
                }
            }
        }
    }
};

int coordinate(const Json& json, int token) {
    auto name = json.string(token);
    const char* end = name.data() + name.size();
    int rank = 0;
    if (name.size() < 2 || name[0] < 'a' || name[0] > 'o' ||
        name[1] < '1' || name[1] > '9')
        throw Invalid("Invalid move coordinate");
    auto read = std::from_chars(name.data() + 1, end, rank);
    if (read.ec != std::errc{} || read.ptr != end || rank > side)
        throw Invalid("Invalid move coordinate");
    return (name[0] - 'a') * side + rank - 1;
}

struct InitialPosition { int attacker, turn, left; };

template<bool track_threats>
InitialPosition load_position(const Json& json, int document, int override_plies,
                              Board<track_threats>& board) {
    const char* rules_error = "Expected a 15x15 freestyle Gomoku position";
    if (!json.equals(json.member(document, "rules"), "freestyle") ||
        json.integer(json.member(document, "size"), rules_error) != side)
        throw Invalid(rules_error);
    int color = json.member(document, "attacker");
    int attacker;
    if (json.equals(color, "black")) attacker = 0;
    else if (json.equals(color, "white")) attacker = 1;
    else throw Invalid("Invalid attacker");

    int history = json.member(document, "history");
    if (json[history].kind != '[') throw Invalid("Invalid game history");
    int turn = 0;
    for (int i = history + 1; i < json[history].next; i = json[i].next) {
        int move = coordinate(json, i);
        if (!board.empty()[move]) throw Invalid("Repeated move in history");
        board.change(move, turn, true);
        if (board.complete[turn]) throw Invalid("The initial game has already ended");
        turn = 1-turn;
    }
    const char* ply_error = "Invalid verification ply limit";
    int target = override_plies == 0 ?
        json.integer(json.member(document, "target_plies"), ply_error) : override_plies;
    if (target <= json[history].count || target > squares) throw Invalid(ply_error);
    return {attacker, turn, target - json[history].count};
}

class Checker {
public:
    Checker(const Json& json, Clock::time_point deadline) : json(json), deadline(deadline) {}

    void verify(int document, int override_plies) {
        auto [color, turn, left] = load_position(json, document, override_plies, board);
        attacker = color;

        int nodes = json.member(document, "nodes");
        if (json[nodes].kind != '[') throw Invalid("Invalid proof node list");
        for (int i = nodes + 1; i < json[nodes].next; i = json[i].next) offsets.push_back(i);
        seen.resize(offsets.size());
        walk(json.member(document, "root"), turn, left);
        check_time(deadline);
        if (visited != offsets.size()) throw Invalid("Proof contains unreachable nodes");
    }

    std::size_t visited = 0;
    std::size_t edges = 0;

private:
    struct Position {
        std::array<Mask, 2> stones;
        int turn = 0;
        int left = -1;
    };
    const Json& json;
    Clock::time_point deadline;
    Board<> board;
    int attacker = 0;
    std::vector<int> offsets;
    std::vector<Position> seen;

    int move_at(int token, const Mask& empty, const char* reason) const {
        int move = json.integer(token, reason);
        if (move < 0 || move >= squares || !empty[move]) throw Invalid(reason);
        return move;
    }

    void follow(int child, int move, int turn, int left) {
        ++edges;
        board.change(move, turn, true);
        walk(child, 1-turn, left-1);
        board.change(move, turn, false);
    }

    void walk(int reference, int turn, int left) {
        check_time(deadline);
        const char* reference_error = "Invalid proof node reference";
        int index = json.integer(reference, reference_error);
        if (index < 0 || static_cast<std::size_t>(index) >= offsets.size())
            throw Invalid(reference_error);
        auto& previous = seen[index];
        if (previous.left != -1) {
            if (previous.stones != board.stones || previous.turn != turn || previous.left != left)
                throw Invalid("Shared node reached with different stones or turn");
            return;
        }
        previous = {board.stones, turn, left};
        ++visited;

        int node = offsets[index];
        int count = json[node].count;
        if (json[node].kind != '[' || count == 0) throw Invalid("Invalid proof node");
        int kind = node + 1;
        if (board.complete[1-attacker]) throw Invalid("Defender made five");
        if (board.complete[attacker]) {
            if (count != 1 || !json.equals(kind, "won")) throw Invalid("Play continued after five");
            return;
        }
        if (left <= 0) throw Invalid("Ply limit reached before five");

        int first = json[kind].next;
        Mask empty = board.empty();
        if (turn == attacker && count == 3 && json.equals(kind, "play")) {
            int move = move_at(first, empty, "Illegal attacking move");
            follow(json[first].next, move, turn, left);
            return;
        }
        if (turn != attacker && count == 3 &&
            (json.equals(kind, "block") || json.equals(kind, "fork"))) {
            if (left < 2 || board.immediate[turn])
                throw Invalid("Immediate threat does not cover every reply");
            const char* win_error = "Claimed winning square does not make five";
            int move = move_at(first, empty, win_error);
            if (!board.wins_at(move, attacker)) throw Invalid(win_error);
            int other = json[first].next;
            // One defending stone can occupy only one immediate winning square.
            if (json.equals(kind, "fork")) {
                const char* fork_error = "Fork needs two distinct winning squares";
                int second = move_at(other, empty, fork_error);
                if (second == move || !board.wins_at(second, attacker)) throw Invalid(fork_error);
            } else {
                follow(other, move, turn, left);
            }
            return;
        }
        if (turn != attacker && count == 2 && json.equals(kind, "reply") &&
            json[first].kind == '[') {
            if (empty.none()) throw Invalid("The board is full without a winner");
            for (int edge = first + 1; edge < json[first].next; edge = json[edge].next) {
                const char* reply_error = "Illegal or duplicate defending move";
                if (json[edge].kind != '[' || json[edge].count != 2) throw Invalid(reply_error);
                int move = move_at(edge+1, empty, reply_error);
                empty.reset(move);
                follow(json[edge+1].next, move, turn, left);
            }
            if (empty.any()) throw Invalid("A legal defender reply has no proof");
            return;
        }
        throw Invalid("Proof node does not match the position");
    }
};

struct OpenBranch : Invalid {
    explicit OpenBranch(const char* reason, int move = -1) : Invalid(reason) {
        if (move >= 0) variation.push_back(move);
    }
    // Moves are added while unwinding, with the root move last.
    std::vector<int> variation;
};

class SparseChecker {
public:
    SparseChecker(const Json& json, Clock::time_point deadline) : json(json), deadline(deadline) {}

    void verify(int document, int override_plies) {
        auto [color, turn, left] = load_position(json, document, override_plies, board);
        attacker = color;
        int root = unpack(json.member(document, "root"));
        replay(root, turn, left, false);
        check_deadline();
    }

    void report() const {
        std::cout << "{\"status\":\"verified\",\"exported_nodes\":" << nodes.size()
                  << ",\"checked_contexts\":" << replayed.size()
                  << ",\"omitted_replies_checked\":" << omitted_checked
                  << ",\"reused_variations\":" << borrowed_checked << "}\n";
    }

private:
    struct Edge { int move, child; };
    struct Node {
        bool attack_turn = false;
        std::vector<Edge> edges;
        Mask gains;
    };
    struct Context {
        std::array<Mask, 2> stones;
        int turn, left, node;
        bool borrowed;

        bool operator==(const Context& other) const {
            return stones == other.stones && turn == other.turn && left == other.left &&
                   node == other.node && borrowed == other.borrowed;
        }
    };
    struct ContextHash {
        std::size_t operator()(const Context& key) const {
            std::size_t result = std::hash<Mask>{}(key.stones[0]);
            auto mix = [&](std::size_t hash) {
                result ^= hash + 0x9e3779b9u + (result << 6) + (result >> 2);
            };
            mix(std::hash<Mask>{}(key.stones[1]));
            mix(static_cast<unsigned>(key.node));
            mix(key.left * 4 + key.turn * 2 + key.borrowed);
            return result;
        }
    };
    struct Placement {
        Board<true>& board;
        int move, player;
        Placement(Board<true>& board, int move, int player)
            : board(board), move(move), player(player) { board.change(move, player, true); }
        ~Placement() { board.change(move, player, false); }
    };
    static constexpr std::size_t cache_limit = 100000;
    const Json& json;
    Clock::time_point deadline;
    Board<true> board;
    int attacker = 0;
    std::vector<Node> nodes;
    std::unordered_map<Context, bool, ContextHash> forced;
    std::unordered_set<Context, ContextHash> replayed;
    std::size_t omitted_checked = 0, borrowed_checked = 0;

    void check_deadline() const {
        check_time(deadline, "Verification time limit reached");
    }

    int unpack(int token) {
        check_deadline();
        if (json[token].kind == 'n') return -1;
        Node node;
        int turn = json.member(token, "turn");
        if (json.equals(turn, "attacker")) node.attack_turn = true;
        else if (!json.equals(turn, "defender")) throw Invalid("Invalid node turn");
        int edges = json.member(token, "edges");
        if (json[edges].kind != '[') throw Invalid("Invalid edge list");
        Mask listed;
        for (int i = edges+1; i < json[edges].next; i = json[i].next) {
            if (json[i].kind != '[' || json[i].count != 2) throw Invalid("Invalid tree edge");
            int move = coordinate(json, i+1);
            if (listed[move]) throw Invalid("Duplicated edge");
            listed.set(move);
            node.edges.push_back({move, unpack(json[i+1].next)});
        }
        int gains = json.member(token, "gains", false);
        if (gains >= 0) {
            if (json[gains].kind != '[') throw Invalid("Invalid gain list");
            for (int i = gains+1; i < json[gains].next; i = json[i].next)
                node.gains.set(coordinate(json, i));
        }
        int index = static_cast<int>(nodes.size());
        nodes.push_back(std::move(node));
        return index;
    }

    bool forcing(int turn, int left, const Mask* allowed = nullptr) {
        Context key{board.stones, turn, left, -1, false};
        if (!allowed) {
            auto found = forced.find(key);
            if (found != forced.end()) return found->second;
        }
        bool result = search_threats(turn, left, allowed);
        if (!allowed && forced.size() < cache_limit) forced.emplace(key, result);
        return result;
    }

    bool search_threats(int turn, int left, const Mask* allowed) {
        check_deadline();
        int defender = 1-attacker;
        if (board.complete[defender]) return false;
        if (board.complete[attacker]) return true;
        if (left <= 0) return false;
        Mask wins = board.wins(attacker), danger = board.wins(defender);
        if (turn == defender) {
            if (danger.any() || wins.none() || left < 2) return false;
            // A single defense cannot occupy two distinct winning squares.
            if (wins.count() > 1) return true;
            Placement block(board, first(wins), defender);
            return forcing(attacker, left-1);
        }
        if ((allowed ? wins & *allowed : wins).any()) return true;
        if (left < 3 || danger.count() > 1) return false;
        Mask candidates = danger.any() ? danger : board.threats(attacker);
        if (allowed) candidates &= *allowed;
        for (int move = 0; move < squares; ++move) {
            if (!candidates[move]) continue;
            Placement gain(board, move, attacker);
            if (forcing(defender, left-1)) return true;
        }
        return false;
    }

    static int first(const Mask& moves) {
        for (int i = 0; i < squares; ++i)
            if (moves[i]) return i;
        return -1;
    }

    void descend(Edge edge, int turn, int left, bool borrowed) {
        Placement stone(board, edge.move, turn);
        try {
            replay(edge.child, 1-turn, left-1, borrowed);
        } catch (OpenBranch& failure) {
            failure.variation.push_back(edge.move);
            throw;
        }
    }

    void replay(int id, int turn, int left, bool borrowed) {
        Context key{board.stones, turn, left, id, borrowed};
        if (replayed.find(key) != replayed.end()) return;
        replay_node(id, turn, left, borrowed);
        if (replayed.size() < cache_limit) replayed.insert(key);
    }

    void replay_node(int id, int turn, int left, bool borrowed) {
        check_deadline();
        if (board.complete[1-attacker]) throw OpenBranch("Defender made five");
        if (board.complete[attacker]) return;
        if (left <= 0) throw OpenBranch("Ply limit reached before five");
        if (id < 0) {
            if (forcing(turn, left)) return;
            throw OpenBranch("Missing continuation");
        }
        const Node& node = nodes[id];
        if (node.attack_turn != (turn == attacker))
            throw Invalid("Exported turn does not match the board");
        Mask empty = board.empty();
        if (!borrowed) {
            if ((node.gains & ~empty).any()) throw Invalid("Exported move occupies a stone");
            for (Edge edge : node.edges)
                if (!empty[edge.move]) throw Invalid("Exported move occupies a stone");
        }
        if (turn == attacker) {
            OpenBranch last_failure("No verified attacking move in the exported tree");
            for (Edge edge : node.edges) {
                if (!empty[edge.move]) continue;
                try {
                    descend(edge, turn, left, borrowed);
                    return;
                } catch (const OpenBranch& failure) {
                    last_failure = failure;
                }
            }
            Mask legal_gains = node.gains & empty;
            if (legal_gains.any() && forcing(turn, left, &legal_gains)) return;
            throw last_failure;
        }
        defend(node, turn, left, borrowed, empty);
    }

    void defend(const Node& node, int turn, int left, bool borrowed, const Mask& empty) {
        if (board.wins(turn).any())
            throw OpenBranch("Defender can win immediately", first(board.wins(turn)));
        Mask wins = board.wins(attacker);
        if (left >= 2 && wins.count() > 1) return;
        Mask replies = left >= 2 && wins.any() ? wins : empty;
        if (replies.none()) throw OpenBranch("The board is full without a winner");

        constexpr int omitted = -2;
        std::array<int, squares> children;
        children.fill(omitted);
        std::array<int, 4> alternatives;
        std::size_t count = 0;
        for (Edge edge : node.edges) {
            children[edge.move] = edge.child;
            if (edge.child >= 0 && count < alternatives.size()) alternatives[count++] = edge.child;
        }
        for (int move = 0; move < squares; ++move) {
            if (!replies[move]) continue;
            if (children[move] != omitted) {
                descend({move, children[move]}, turn, left, borrowed);
                continue;
            }
            Placement defense(board, move, turn);
            if (!verify_omission(left, alternatives, count))
                throw OpenBranch("Omitted defender reply has no checked continuation", move);
            ++omitted_checked;
        }
    }

    bool verify_omission(int left, const std::array<int, 4>& alternatives, std::size_t count) {
        if (forcing(attacker, std::min(left-1, 5))) return true;
        for (std::size_t i = 0; i < count; ++i) {
            try {
                // Recheck the variation against the real defending stone.
                replay(alternatives[i], attacker, left-1, true);
                ++borrowed_checked;
                return true;
            } catch (const OpenBranch&) {
                check_deadline();
            }
        }
        return left > 6 && forcing(attacker, left-1);
    }
};
}

int main(int argc, char** argv) {
    double seconds = 10;
    int max_plies = 0;
    for (int i = 1; i < argc; ++i) {
        std::string_view argument = argv[i];
        try {
            if (argument == "--help" && argc == 2) {
                std::cout << "Usage: " << argv[0] << " [--seconds N] [--max-plies N]\n"
                             "Read an RV2 proof DAG, sparse tree, or solver result as JSON on stdin.\n";
                return 0;
            }
            if (i + 1 == argc) throw std::invalid_argument("Missing option value");
            std::string value = argv[++i];
            std::size_t end = 0;
            if (argument == "--seconds") {
                seconds = std::stod(value, &end);
                if (!std::isfinite(seconds) || seconds <= 0) throw std::invalid_argument(value);
            } else if (argument == "--max-plies") {
                max_plies = std::stoi(value, &end);
                if (max_plies <= 0 || max_plies > squares) throw std::invalid_argument(value);
            }
            if (end != value.size()) throw std::invalid_argument(value);
        } catch (const std::exception&) {
            std::cerr << "Invalid option or value. Use --help for usage.\n";
            return 2;
        }
    }

    std::ios::sync_with_stdio(false);
    auto started = Clock::now();
    auto remaining = Clock::time_point::max() - started;
    auto deadline = seconds >= std::chrono::duration<double>(remaining).count() ?
        Clock::time_point::max() :
        started + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    try {
        std::string input((std::istreambuf_iterator<char>(std::cin)), {});
        Json json(input, deadline);
        int document = json.member(0, "proof_tree", false);
        if (document == -1) document = 0;
        if (json[document].kind == 'n') throw Invalid("No proof tree was exported");
        int format = json.member(document, "format");
        if (json.equals(format, "rv2-proof-dag-v1")) {
            Checker checker(json, deadline);
            checker.verify(document, max_plies);
            std::cout << "{\"status\":\"verified\",\"proof_nodes\":" << checker.visited
                      << ",\"explicit_edges\":" << checker.edges << ",\"tactical_searches\":0}\n";
        } else if (json.equals(format, "rv2-proof-tree-v1")) {
            SparseChecker checker(json, deadline);
            checker.verify(document, max_plies);
            checker.report();
        } else {
            throw Invalid("Unsupported proof format");
        }
        return 0;
    } catch (const OpenBranch& error) {
        std::cout << "{\"status\":\"unverified\",\"reason\":\"" << error.what()
                  << "\",\"variation\":[";
        for (auto i = error.variation.rbegin(); i != error.variation.rend(); ++i) {
            if (i != error.variation.rbegin()) std::cout << ',';
            std::cout << '\"' << static_cast<char>('a' + *i / side) << 1 + *i % side << '\"';
        }
        std::cout << "]}\n";
        return 1;
    } catch (const Invalid& error) {
        std::cout << "{\"status\":\"unverified\",\"reason\":\"" << error.what() << "\"}\n";
        return 1;
    }
}
