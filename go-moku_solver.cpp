// Native port of maximrud/rv2's tactical search, using the freestyle matcher
// in rv2-matched-engine.js. The opening book and the UI are separate.
// This release file includes the proof DAG implementation. Build with GCC and C++20:
//   mkdir -p bin
//   g++ -O3 -std=c++20 go-moku_solver.cpp -o bin/go-moku_solver
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
constexpr int size = 15;
constexpr int white = 0, black = 1;
constexpr int five = 0, open_four = 3, four = 4, open_three = 7;
constexpr int three = 10, open_two = 11, two = 14, one = 15;
constexpr int line_slots = 125;
using Clock = std::chrono::steady_clock;

struct Pattern {
    int type, width, rating, stones = 0, first = -1;
    uint32_t mask, white_bits = 0;
    std::vector<int> gains, downs;

    Pattern(int type, std::string_view shape, int rating)
        : type(type), width(shape.size()), rating(rating), mask((1u << (2 * width)) - 1) {
        for (int i = 0; i < width; ++i) {
            const char cell = shape[i];
            if (cell == 'x') {
                if (first < 0) first = i;
                ++stones;
                white_bits |= 1u << (2 * i);
            }
            if (cell == '-' || cell == '+') gains.push_back(i);
            if (cell == '!' || cell == '+') downs.push_back(i);
        }
    }
};

// Group order matters: the matcher keeps the first matching pattern in each
// group at each anchor, just as the browser does.
const std::vector<std::vector<Pattern>> patterns = {
    {{five, "xxxxx", 0}},
    {{open_four, "+xxxx+", 0}, {four, "xxxx+", 5}, {four, "+xxxx", 5},
     {four, "xxx+x", 5}, {four, "x+xxx", 5}, {four, "xx+xx", 5}},
    {{open_three, ".+xxx+.", 4}, {open_three, "!xxx+!", 3},
     {open_three, "!+xxx!", 3}, {open_three, "!xx+x!", 2},
     {open_three, "!x+xx!", 2}, {three, "xxx++", 1}, {three, "++xxx", 1},
     {three, "+xxx+", 1}, {three, "x+xx+", 1}, {three, "+xx+x", 1},
     {three, "xx+x+", 1}, {three, "+x+xx", 1}, {three, "xx++x", 1},
     {three, "x++xx", 1}, {three, "x+x+x", 1}},
    {{open_two, ".-+xx+-.", 2}, {open_two, ".+xx+-.", 2}, {open_two, ".-+xx+.", 2},
     {open_two, ".+xx+.", 2}, {open_two, "!xx+-.", 2}, {open_two, ".-+xx!", 2},
     {open_two, ".+x+x+.", 1}, {open_two, "!x+x+.", 1}, {open_two, ".+x+x!", 1},
     {open_two, "!x++x!", 1}, {two, "xx+--", 0}, {two, "--+xx", 0},
     {two, "+xx+-", 0}, {two, "-+xx+", 0}, {two, "x+x+-", 0}, {two, "-+x+x", 0},
     {two, "+x+x+", 0}, {two, "x++x+", 0}, {two, "+x++x", 0}, {two, "x+++x", 0}},
    {{one, "..--x--..", 0}, {one, "..-x--..", 0}, {one, "..--x-..", 0},
     {one, "..-x-..", 0}, {one, ".-x--..", 0}, {one, ".--x-..", 0},
     {one, ".-x-..", 0}, {one, "..-x-.", 0}, {one, ".x-...", 0}, {one, "...-x.", 0}},
};

struct Address { int number, offset; };
struct Geometry {
    std::array<std::array<Address,4>,256> square{};
    std::array<std::array<int,size>,line_slots> reverse{};
    std::array<int,line_slots> length{};
    Geometry() {
        for (int r = 0; r < size; ++r) {
            for (int c = 0; c < size; ++c) {
                const int p = 16 * r + c;
                square[p] = {{{r,c}, {32+c,r}, {64+c-r+14,std::min(r,c)},
                              {96+c+r,c+r>14 ? 14-c : r}}};
                for (const auto [line, offset] : square[p]) {
                    reverse[line][offset] = p;
                    length[line] = std::max(length[line], offset + 1);
                }
            }
        }
    }
};
const Geometry geometry;

constexpr int pattern_group_stride = 32;
const auto patterns_by_id = [] {
    std::array<const Pattern*, 5 * pattern_group_stride> index{};
    for (std::size_t group = 0; group < patterns.size(); ++group)
        for (std::size_t item = 0; item < patterns[group].size(); ++item)
            index[group * pattern_group_stride + item] = &patterns[group][item];
    return index;
}();

struct Figure {
    // Type uses the high nibble, followed by three rating bits and the color.
    uint8_t pattern_id, number, offset, attributes;

    int color() const { return attributes & 1; }
    int rating() const { return (attributes >> 1) & 7; }
    int type() const { return attributes >> 4; }
    const Pattern& pattern() const { return *patterns_by_id[pattern_id]; }
};

void matchLine(std::vector<Figure>& matches, uint32_t stroke, int length) {
    constexpr uint32_t white_mask = 0x55555555u, black_mask = 0xaaaaaaaau;
    int count[] = {std::popcount(stroke & white_mask), std::popcount(stroke & black_mask)};
    int anchor = 0;
    for (auto probe = stroke; probe; probe >>= 2, ++anchor) {
        const unsigned stone = probe & 3u;
        if (!stone) continue;
        const int color = stone == 2u ? black : white;
        uint8_t group_id = 0;
        for (const auto& group : patterns) {
            if (group.front().type > open_two) break;
            uint8_t pattern_id = group_id;
            group_id += pattern_group_stride;
            for (const auto& pattern : group) {
                const auto id = pattern_id++;
                const int start = anchor - pattern.first;
                if (pattern.type > open_two || pattern.stones > count[color] ||
                    start < 0 || start + pattern.width > length) continue;
                if (((stroke >> (2 * start)) & pattern.mask) != (pattern.white_bits << color)) continue;
                const auto attributes = uint8_t((pattern.type << 4) | (pattern.rating << 1) | color);
                matches.push_back({id, 0, uint8_t(start), attributes});
                break;
            }
        }
        --count[color];
    }
}

void scanLine(std::vector<Figure>& figures, uint32_t stroke, int line) {
    if (!stroke) return;
    struct Entry {
        uint64_t signature = 0;
        std::vector<Figure> matches;
    };
    // Unchanged strokes recur across branches and different board lines.
    // The fixed cache stores relative matches, leaving coordinate order intact.
    constexpr int cache_bits = 14;
    constexpr std::size_t slots = 1u << cache_bits;
    static std::array<Entry, slots> cache;
    const int length = geometry.length[line];
    const uint64_t signature = (uint64_t(stroke) << 4) | length;
    const uint64_t hash = (signature ^ (signature >> 16)) * 11400714819323198485ull;
    auto& entry = cache[hash >> (64 - cache_bits)];
    if (entry.signature != signature) {
        entry.signature = signature;
        entry.matches.clear();
        matchLine(entry.matches, stroke, length);
    }
    for (auto figure : entry.matches) {
        figure.number = uint8_t(line);
        figures.push_back(figure);
    }
}

struct BoardStrokes {
    std::array<uint32_t,line_slots> lines{};

    bool occupied(int square) const {
        const auto [row, col] = geometry.square[square][0];
        return (lines[row] >> (2 * col)) & 3u;
    }

    void place(int square, int color) {
        if (occupied(square)) throw std::invalid_argument("occupied square");
        for (const auto [line, offset] : geometry.square[square])
            lines[line] |= 1u << (2 * offset + color);
    }

    void remove(int square, int color) {
        for (const auto [line, offset] : geometry.square[square]) {
            lines[line] &= ~(1u << (2 * offset + color));
        }
    }
};

struct PlacedStone {
    BoardStrokes& board;
    int square, color;
    PlacedStone(BoardStrokes& board, int square, int color)
        : board(board), square(square), color(color) { board.place(square, color); }
    ~PlacedStone() { board.remove(square, color); }
    PlacedStone(const PlacedStone&) = delete;
    PlacedStone& operator=(const PlacedStone&) = delete;
};

struct Layout {
    std::vector<Figure> figures;
    int hand = black, count = 0;

    void sortFigures() {
        if (figures.size() < 2) return;
        const auto rank = [this](const Figure& figure) {
            return figure.type() + (figure.color() == hand ? 0 : 2);
        };
        std::array<std::size_t, open_two + 3> bucket{};
        for (const auto& figure : figures) ++bucket[rank(figure)];
        std::size_t start = 0;
        for (auto& count : bucket) {
            const std::size_t end = start + count;
            count = start;
            start = end;
        }
        static std::vector<Figure> scratch;
        scratch.resize(figures.size());
        for (const auto& figure : figures) scratch[bucket[rank(figure)]++] = figure;
        std::copy(scratch.begin(), scratch.end(), figures.begin());
    }

    Layout(const std::vector<int>& history, BoardStrokes& board) {
        for (const int p : history) {
            board.place(p, hand);
            hand = 1 - hand;
        }
        count = history.size();
        // Vertex.estimate immediately filters the initial layout to OPEN_TWO.
        for (int line = 0; line < line_slots; ++line) scanLine(figures, board.lines[line], line);
        sortFigures();
    }

    Layout() = default;

    Layout child(int square, const BoardStrokes& board) const {
        Layout next;
        next.hand = 1 - hand;
        next.count = count + 1;
        auto addresses = geometry.square[square];
        next.figures.reserve(figures.size() + 12);
        for (const auto& figure : figures)
            if (addresses[figure.number >> 5].number != figure.number)
                next.figures.push_back(figure);
        for (const auto [line, unused] : addresses) {
            (void) unused;
            scanLine(next.figures, board.lines[line], line);
        }
        next.sortFigures();
        return next;
    }

    std::vector<int> moves(int maximum, bool defense) const {
        std::vector<int> result;
        std::bitset<256> seen;
        for (const auto& fig : figures) {
            if (fig.type() > maximum || (fig.color() != hand) != defense) continue;
            const auto& offsets = defense ? fig.pattern().downs : fig.pattern().gains;
            for (const int offset : offsets) {
                const int p = geometry.reverse[fig.number][fig.offset + offset];
                if (!seen.test(p)) {
                    seen.set(p);
                    result.push_back(p);
                }
            }
        }
        return result;
    }
};

struct Limit {};
struct Search {
    Clock::time_point deadline;
    uint64_t nodes = 0, visits = 0;
    uint64_t node_limit;
    int target;
    bool retain_proof;

    void check() {
        if ((++visits & 63u) == 0 && Clock::now() >= deadline) throw Limit{};
    }
    void created() {
        if (++nodes > node_limit) throw Limit{};
        check();
    }
};

struct Vertex {
    struct Edge {
        int square;
        std::unique_ptr<Vertex> child;
    };
    Layout layout;
    int attacker;
    int state = 0, rating = 0;
    bool expanded = false;
    std::vector<Edge> edges;
    std::unique_ptr<std::vector<Edge>> proof_replies;

    Vertex(Layout position, int attacker) : layout(std::move(position)), attacker(attacker) {
        const bool attacking = attacker == layout.hand;
        const auto& figures = layout.figures;
        state = attacking ? -1 : 1;
        if (figures.empty()) return;
        const auto& top = figures.front();
        const int type = top.type();
        if (top.color() == layout.hand) {
            if (type == five) state = 1;
            else if (type == four || type == open_four) state = 2;
            else if (type == open_three) state = 4;
            else if (type == three || type == open_two) state = attacking ? 0 : 1;
        } else {
            if (type == five) state = -1;
            else if (type == open_four) state = -3;
            else if (type == four || type == open_three) state = 0;
        }
        for (const auto& f : figures)
            rating += f.color() == layout.hand ? f.rating() : -f.rating();
    }

    static bool preferred(const Edge& a, const Edge& b) {
        const int first = a.child->state, second = b.child->state;
        if (first == second) return a.child->rating < b.child->rating;
        if ((second >= 0 && first <= 0) || (second <= 0 && first >= 0)) return first < second;
        return first > second;
    }

    void update(bool retain_proof) {
        if (!expanded || edges.empty() || state == -128) return;
        if (!std::is_sorted(edges.begin(), edges.end(), preferred))
            std::stable_sort(edges.begin(), edges.end(), preferred);
        const int best = edges.front().child->state;
        if (attacker == layout.hand) {
            if (best < 0 && best != -128) {
                state = -best + 1;
                edges.erase(std::find_if(edges.begin(), edges.end(), [best](const Edge& edge) {
                    return edge.child->state != best;
                }), edges.end());
            } else if (best > 0) {
                state = -1;
                expanded = false;
                edges.clear();
            }
        } else if (best < 0 && best != -128) {
            state = 1;
            expanded = false;
            edges.clear();
        } else if (best > 0) {
            state = -best - 1;
            const auto shorter = [best](const Edge& edge) {
                return !edge.child->expanded && edge.child->state != best;
            };
            if (retain_proof) {
                // Keep the shorter defenses in the proof without changing
                // the active search tree or move order.
                auto keep = edges.begin();
                for (auto edge = edges.begin(); edge != edges.end(); ++edge) {
                    if (shorter(*edge)) {
                        if (!proof_replies) proof_replies = std::make_unique<std::vector<Edge>>();
                        proof_replies->push_back(std::move(*edge));
                    } else {
                        if (keep != edge) *keep = std::move(*edge);
                        ++keep;
                    }
                }
                edges.erase(keep, edges.end());
            } else {
                std::erase_if(edges, shorter);
            }
        }
    }

    void expand(bool all, Search& search, BoardStrokes& board) {
        const int top = layout.figures.front().type();
        std::vector<int> choices;
        if (top == four) {
            choices = layout.moves(four, true);
        } else if (top == open_three) {
            choices = layout.moves(three, false);
            for (const int p : layout.moves(open_three, true))
                if (std::find(choices.begin(), choices.end(), p) == choices.end()) choices.push_back(p);
        } else {
            choices = layout.moves(open_two, false);
        }
        expanded = true;
        for (const int p : choices) {
            search.created();
            const PlacedStone stone(board, p, layout.hand);
            auto child = std::make_unique<Vertex>(layout.child(p, board), attacker);
            if (std::abs(child->state) > search.target - layout.count + 1) child->state = 0;
            const bool enough = !all && child->state < 0;
            if (enough) edges.clear();
            edges.push_back({p, std::move(child)});
            if (enough) break;
        }
        update(search.retain_proof);
    }

    void estimate(int level, bool all, Search& search, BoardStrokes& board) {
        search.check();
        if (!state && !expanded && level > 0) expand(all, search, board);
        if (state || !expanded || level <= 1) return;
        bool changed = false;
        for (auto& edge : edges) {
            auto& child = *edge.child;
            const int previous = child.state;
            const PlacedStone stone(board, edge.square, layout.hand);
            child.estimate(level - 1, false, search, board);
            changed |= previous != child.state;
            if (!all && (child.state < 0 || (attacker != layout.hand && !child.state))) break;
        }
        // The previous update already saw this ordering and these states.
        if (changed) update(search.retain_proof);
    }

    std::vector<int> resultMoves() const {
        if (expanded) {
            std::vector<int> result;
            for (const auto& edge : edges) {
                if (edge.child->state != edges.front().child->state) break;
                result.push_back(edge.square);
            }
            return result;
        }
        if (state > 0 && state < 4) return layout.moves(four, false);
        if (state >= 4 && state < 6) return layout.moves(open_three, false);
        if (state < 0 && state > -5) return layout.moves(open_four, true);
        return {};
    }
};

int parseSquare(std::string_view text) {
    if (text.size() < 2 || text.size() > 3 || text[0] < 'a' || text[0] > 'o' ||
        text[1] < '1' || text[1] > '9' ||
        (text.size() == 3 && (text[2] < '0' || text[2] > '9')))
        throw std::invalid_argument("invalid coordinate");
    const int row = (text[1] - '0') * (text.size() == 3 ? 10 : 1) +
                    (text.size() == 3 ? text[2] - '0' : 0);
    if (row > size) throw std::invalid_argument("invalid row");
    return 16 * (size - row) + text[0] - 'a';
}

std::string coordinate(int square) {
    return char('a' + square % 16) + std::to_string(size - square / 16);
}

void printMoves(const std::vector<int>& moves) {
    std::cout << '[';
    for (std::size_t i = 0; i < moves.size(); ++i) {
        if (i) std::cout << ',';
        std::cout << '"' << coordinate(moves[i]) << '"';
    }
    std::cout << ']';
}

void printProofNode(const Vertex& vertex, int winner, int& remaining, bool& truncated) {
    if (remaining == 0) {
        truncated = true;
        std::cout << "null";
        return;
    }
    --remaining;
    const bool attacker_turn = vertex.layout.hand == winner;
    std::cout << "{\"turn\":\"" << (attacker_turn ? "attacker" : "defender")
              << "\",\"state\":" << vertex.state << ",\"edges\":[";
    bool first = true;
    auto printEdges = [&](const std::vector<Vertex::Edge>& edges) {
        for (const auto& edge : edges) {
            if (attacker_turn ? edge.child->state >= 0 : edge.child->state <= 0) continue;
            if (remaining == 0) {
                truncated = true;
                break;
            }
            if (!first) std::cout << ',';
            first = false;
            std::cout << "[\"" << coordinate(edge.square) << "\",";
            printProofNode(*edge.child, winner, remaining, truncated);
            std::cout << ']';
        }
    };
    printEdges(vertex.edges);
    if (vertex.proof_replies) printEdges(*vertex.proof_replies);
    std::cout << ']';
    if (attacker_turn && !vertex.expanded) {
        std::cout << ",\"gains\":";
        printMoves(vertex.resultMoves());
    }
    std::cout << '}';
}

void printProof(const Vertex& root, const std::vector<int>& history, int winner, int target) {
    std::cout << "{\"format\":\"rv2-proof-tree-v1\",\"rules\":\"freestyle\",\"size\":15"
              << ",\"attacker\":\"" << (winner == black ? "black" : "white")
              << "\",\"target_plies\":" << target << ",\"history\":";
    printMoves(history);
    std::cout << ",\"root\":";
    int remaining = 20000;
    bool truncated = false;
    printProofNode(root, winner, remaining, truncated);
    std::cout << ",\"truncated\":" << (truncated ? "true" : "false") << '}';
}

Vertex estimate(const Layout& position, int attacker, int depth, Search& search, BoardStrokes& board) {
    Vertex root(position, attacker);
    const int target = search.target - position.count + 1;
    const int levels = std::max(0, std::min(target - 2, depth));
    for (int level = 0; level <= levels && !root.state; ++level) {
        root.estimate(level, true, search, board);
    }
    if ((attacker == position.hand && root.state < 0) ||
        (attacker != position.hand && root.state > 0) || std::abs(root.state) > target)
        root.state = 0;
    return root;
}

std::vector<int> rankedLegalMoves(const BoardStrokes& board, int hand) {
    constexpr std::array attack{0, 2, 15, 200, 100000};
    constexpr std::array defense{0, 1, 8, 70, 70000};
    std::array<int, 256> scores{};
    for (int line = 0; line < line_slots; ++line) {
        for (int offset = 0; offset + 5 <= geometry.length[line]; ++offset) {
            const auto window = (board.lines[line] >> (2 * offset)) & 1023u;
            const int own = std::popcount(window & (0x155u << hand));
            const int other = std::popcount(window & (0x155u << (1 - hand)));
            if ((own && other) || own == 5 || other == 5) continue;
            const int score = attack[own] + defense[other];
            for (int i = 0; i < 5; ++i) scores[geometry.reverse[line][offset + i]] += score;
        }
    }
    std::vector<int> legal;
    for (int row = 0; row < size; ++row)
        for (int col = 0; col < size; ++col)
            if (!board.occupied(16 * row + col)) legal.push_back(16 * row + col);
    std::stable_sort(legal.begin(), legal.end(), [&](int a, int b) { return scores[a] > scores[b]; });
    return legal;
}

// Included inside the native solver's implementation namespace.

class CompleteProof {
    using Position = std::array<uint64_t, 8>;
    struct PositionHash {
        std::size_t operator()(const Position& stones) const {
            uint64_t hash = 0;
            for (const auto word : stones)
                hash ^= word + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            return hash;
        }
    };
    enum Step { won, play, block, fork, reply };
    struct Node {
        Step step;
        int move = -1, next = -1;
        std::vector<std::pair<int,int>> replies;
    };
    struct Threats {
        bool complete = false;
        std::bitset<256> wins;
    };

    BoardStrokes& board;
    const int attacker;
    const Clock::time_point deadline;
    const uint64_t visit_limit;
    uint64_t visits = 0;
    Position position{};
    std::unordered_map<Position, int, PositionHash> positions;
    std::vector<Node> nodes;

    uint64_t& word(int square, int hand) { return position[4 * hand + square / 64]; }
    static uint64_t bit(int square) { return uint64_t{1} << (square % 64); }

    struct Placement {
        CompleteProof& proof;
        int square, hand;
        PlacedStone stone;
        Placement(CompleteProof& proof, int p, int h)
            : proof(proof), square(p), hand(h), stone(proof.board, p, h) {
            proof.word(square, hand) |= bit(square);
        }
        ~Placement() { proof.word(square, hand) ^= bit(square); }
    };

    static constexpr uint32_t lanes = 0x15555555u;

    static uint32_t starts(int length) {
        return lanes & ((uint32_t{1} << (2 * (length - 4))) - 1);
    }

    static void collect(std::bitset<256>& moves, int line, uint32_t offsets) {
        while (offsets) {
            moves.set(geometry.reverse[line][std::countr_zero(offsets) / 2]);
            offsets &= offsets - 1;
        }
    }

    Threats threats(int hand) const {
        Threats result;
        for (int line = 0; line < line_slots; ++line) {
            const int length = geometry.length[line];
            const uint32_t stroke = board.lines[line];
            const uint32_t own = (stroke >> hand) & lanes;
            if (length < 5 || std::popcount(own) < 4) continue;
            const auto five_starts = own & (own >> 2) & (own >> 4) & (own >> 6) & (own >> 8);
            if (five_starts) result.complete = true;
            uint32_t points = 0;
            for (int hole = 0; hole < 5; ++hole) {
                auto bits = starts(length);
                for (int i = 0; i < 5; ++i)
                    if (i != hole) bits &= own >> (2 * i);
                points |= bits << (2 * hole);
            }
            collect(result.wins, line, points & ~(stroke | (stroke >> 1)));
        }
        return result;
    }

    std::bitset<256> gains() const {
        std::bitset<256> result;
        for (int line = 0; line < line_slots; ++line) {
            const int length = geometry.length[line];
            const uint32_t stroke = board.lines[line];
            const uint32_t own = (stroke >> attacker) & lanes;
            if (length < 5 || std::popcount(own) < 3) continue;
            const uint32_t empty = lanes & ~(stroke | (stroke >> 1));
            uint32_t points = 0;
            for (int first = 0; first < 5; ++first) {
                for (int second = first + 1; second < 5; ++second) {
                    auto bits = starts(length) & (empty >> (2 * first)) & (empty >> (2 * second));
                    for (int i = 0; i < 5; ++i)
                        if (i != first && i != second) bits &= own >> (2 * i);
                    points |= (bits << (2 * first)) | (bits << (2 * second));
                }
            }
            collect(result, line, points);
        }
        return result;
    }

    int keep(Node node) {
        if (nodes.size() >= 120000) throw Limit{};
        const int index = nodes.size();
        positions.emplace(position, index);
        nodes.push_back(std::move(node));
        return index;
    }

    static int first(const std::bitset<256>& squares) {
        for (int i = 0; i < 256; ++i)
            if (squares.test(i)) return i;
        return -1;
    }

    using Edges = std::vector<Vertex::Edge>;

    static std::array<const Edges*, 2> edges(const Vertex* candidate) {
        return candidate ? std::array<const Edges*, 2>{&candidate->edges, candidate->proof_replies.get()}
                         : std::array<const Edges*, 2>{};
    }

    int descend(int move, const Vertex* candidate, int hand, int left, int forcing_left) {
        const Placement stone(*this, move, hand);
        return build(candidate, 1 - hand, left - 1, forcing_left);
    }

    int defend(const Vertex* candidate, int hand, int left, int forcing_left,
               const Threats& offense, const Threats& defense) {
        if (defense.wins.any()) return -1;
        const auto lists = edges(candidate);
        auto continuation = [&](int move) {
            for (const auto* list : lists) {
                if (!list) continue;
                for (const auto& edge : *list)
                    if (edge.square == move)
                        return descend(move, edge.child.get(), hand, left, forcing_left);
            }
            int next = descend(move, nullptr, hand, left, forcing_left);
            if (next >= 0) return next;
            int alternatives = 0;
            for (const auto* list : lists) {
                if (!list) continue;
                for (const auto& edge : *list) {
                    next = descend(move, edge.child.get(), hand, left, forcing_left);
                    if (next >= 0 || ++alternatives == 4) return next;
                }
            }
            return -1;
        };

        if (offense.wins.any()) {
            if (left < 2) return -1;
            const int move = first(offense.wins);
            auto other = offense.wins;
            other.reset(move);
            if (other.any()) return keep({fork, move, first(other), {}});
            const int next = continuation(move);
            return next < 0 ? -1 : keep({block, move, next, {}});
        }
        if (!candidate) return -1;
        Node node{reply, -1, -1, {}};
        for (int row = 0; row < size; ++row) {
            for (int col = 0; col < size; ++col) {
                const int move = 16 * row + col;
                if (board.occupied(move)) continue;
                const int next = continuation(move);
                if (next < 0) return -1;
                node.replies.emplace_back(move, next);
            }
        }
        return node.replies.empty() ? -1 : keep(std::move(node));
    }

public:
    CompleteProof(BoardStrokes& position_board, const std::vector<int>& history, int winner,
                  Clock::time_point stop, uint64_t visit_limit)
        : board(position_board), attacker(winner), deadline(stop), visit_limit(visit_limit) {
        int hand = black;
        for (const int p : history) {
            word(p, hand) |= bit(p);
            hand = 1 - hand;
        }
    }

    int build(const Vertex* candidate, int hand, int left, int forcing_left = 5) {
        ++visits;
        if ((visit_limit && visits > visit_limit) ||
            ((visits & 63) == 0 && Clock::now() >= deadline)) throw Limit{};
        const auto saved = positions.find(position);
        if (saved != positions.end()) return saved->second;
        const auto defense = threats(1 - attacker);
        if (defense.complete) return -1;
        const auto offense = threats(attacker);
        if (offense.complete) return keep({won, -1, -1, {}});
        if (left <= 0) return -1;
        if (hand != attacker) return defend(candidate, hand, left, forcing_left, offense, defense);

        if (offense.wins.any()) {
            const int move = first(offense.wins);
            const int next = descend(move, nullptr, hand, left, forcing_left);
            return next < 0 ? -1 : keep({play, move, next, {}});
        }
        for (const auto* list : edges(candidate)) {
            if (!list) continue;
            for (const auto& edge : *list) {
                if (board.occupied(edge.square)) continue;
                const int next = descend(edge.square, edge.child.get(), hand, left, forcing_left);
                if (next >= 0) return keep({play, edge.square, next, {}});
            }
        }
        if (!forcing_left || left < 3 || defense.wins.count() > 1) return -1;
        auto choices = defense.wins.any() ? defense.wins : gains();
        while (choices.any()) {
            const int move = first(choices);
            choices.reset(move);
            const int next = descend(move, nullptr, hand, left, forcing_left - 1);
            if (next >= 0) return keep({play, move, next, {}});
        }
        return -1;
    }

    int rootMove(int index) const { return nodes[index].move; }

    std::string_view limitReason() const {
        if (visit_limit && visits > visit_limit) return "visit_limit";
        if (nodes.size() >= 120000) return "proof_size_limit";
        return "timeout";
    }

    void print(int root, const std::vector<int>& history, int winner, int target) const {
        std::vector<int> reachable, index(nodes.size(), -1);
        const auto visit = [&](auto&& self, int number) -> void {
            if (index[number] >= 0) return;
            index[number] = reachable.size();
            reachable.push_back(number);
            const auto& node = nodes[number];
            if (node.step == play || node.step == block) self(self, node.next);
            for (const auto& [move, child] : node.replies) self(self, child);
        };
        visit(visit, root);
        const auto point = [](int p) { return (p % 16) * size + (size - 1 - p / 16); };
        std::cout << "{\"format\":\"rv2-proof-dag-v1\",\"rules\":\"freestyle\",\"size\":15"
                  << ",\"attacker\":\"" << (winner == black ? "black" : "white")
                  << "\",\"target_plies\":" << target << ",\"history\":";
        printMoves(history);
        std::cout << ",\"root\":0,\"nodes\":[";
        bool first_node = true;
        for (const int number : reachable) {
            if (!first_node) std::cout << ',';
            first_node = false;
            const auto& node = nodes[number];
            switch (node.step) {
            case won: std::cout << "[\"won\"]"; break;
            case play: case block:
                std::cout << "[\"" << (node.step == play ? "play" : "block") << "\","
                          << point(node.move) << ',' << index[node.next] << ']';
                break;
            case fork:
                std::cout << "[\"fork\"," << point(node.move) << ',' << point(node.next) << ']';
                break;
            case reply:
                std::cout << "[\"reply\",[";
                for (std::size_t i = 0; i < node.replies.size(); ++i) {
                    if (i) std::cout << ',';
                    const auto [move, child] = node.replies[i];
                    std::cout << '[' << point(move) << ',' << index[child] << ']';
                }
                std::cout << "]]";
                break;
            }
        }
        std::cout << "]}";
    }
};


Vertex estimateQuietBlack(const Layout& position, int depth, int width, int quiet_depth,
                          int preferred, Search& search, BoardStrokes& board) {
    Vertex root(position, black);
    root.state = 0;
    const int plies_left = search.target - position.count;
    if (position.hand != black || plies_left <= 0) return root;
    auto candidates = rankedLegalMoves(board, black);
    const auto chosen = std::find(candidates.begin(), candidates.end(), preferred);
    if (chosen != candidates.end()) std::rotate(candidates.begin(), chosen, chosen + 1);
    candidates.resize(std::min(candidates.size(), static_cast<std::size_t>(width)));
    for (const int move : candidates) {
        search.created();
        const PlacedStone gain(board, move, black);
        Vertex defender(position.child(move, board), black);
        defender.expanded = true;
        const bool wins_now = std::any_of(defender.layout.figures.begin(), defender.layout.figures.end(),
            [](const Figure& figure) { return figure.color() == black && figure.type() == five; });
        if (wins_now) {
            defender.state = -1;
            root.state = 2;
            root.expanded = true;
            root.edges.push_back({move, std::make_unique<Vertex>(std::move(defender))});
            break;
        }
        if (plies_left < 3) continue;
        int longest = 0;
        const auto replies = rankedLegalMoves(board, white);
        for (const int reply : replies) {
            search.created();
            const PlacedStone response(board, reply, white);
            // The tactical search handles each concrete reply. The quiet
            // move is a win only if none of those searches remains open.
            const auto reply_position = defender.layout.child(reply, board);
            auto child = estimate(reply_position, black, depth, search, board);
            if (!child.state && quiet_depth > 1)
                child = estimateQuietBlack(reply_position, depth, std::min(width, 4),
                                           quiet_depth - 1, -1, search, board);
            if (child.state <= 0) {
                longest = 0;
                break;
            }
            longest = std::max(longest, child.state);
            if (search.retain_proof)
                defender.edges.push_back({reply, std::make_unique<Vertex>(std::move(child))});
        }
        if (longest) {
            defender.state = -longest - 1;
            root.state = longest + 2;
            root.expanded = true;
            root.edges.push_back({move, std::make_unique<Vertex>(std::move(defender))});
            break;
        }
    }
    return root;
}

void solve(const std::vector<int>& history, int depth, int timeout_ms, int target, uint64_t node_limit,
           bool export_proof, bool export_dag, int quiet_width, int quiet_depth, int preferred,
           bool expand_root, int fixed_attacker) {
    const auto started = Clock::now();
    const auto deadline = timeout_ms == 0 ? Clock::time_point::max()
                                         : started + std::chrono::milliseconds(timeout_ms);
    Search search{deadline, 0, 0, node_limit, target, export_proof};
    int state = 0, winner = -1;
    bool quiet_win = false;
    std::vector<int> moves;
    BoardStrokes board;
    std::unique_ptr<Vertex> proof;
    std::unique_ptr<CompleteProof> complete;
    int complete_root = -1;
    std::string_view status = "completed";
    std::string_view proof_limit;
    try {
        const Layout layout(history, board);
        auto expandQuiet = [&] {
            auto result = estimateQuietBlack(layout, depth, quiet_width, quiet_depth, preferred, search, board);
            quiet_win = result.state > 0;
            return result;
        };
        int attacker = fixed_attacker < 0 ? layout.hand : fixed_attacker;
        auto result = expand_root ? expandQuiet() : estimate(layout, attacker, depth, search, board);
        if (!expand_root && !result.state) {
            if (fixed_attacker < 0) result = estimate(layout, 1 - layout.hand, depth, search, board);
            if (!result.state && quiet_width) result = expandQuiet();
        }
        if (Clock::now() >= search.deadline) throw Limit{};
        state = result.state;
        if (state) {
            winner = state > 0 ? layout.hand : 1 - layout.hand;
            moves = result.resultMoves();
            if (export_dag) {
                complete = std::make_unique<CompleteProof>(
                    board, history, winner, search.deadline, timeout_ms == 0 ? node_limit : 0);
                try {
                    complete_root = complete->build(&result, layout.hand, target - layout.count);
                    if (complete_root >= 0 && layout.hand == winner)
                        moves = {complete->rootMove(complete_root)};
                } catch (const Limit&) {
                    proof_limit = complete->limitReason();
                }
            } else if (export_proof) {
                proof = std::make_unique<Vertex>(std::move(result));
            }
        }
    } catch (const Limit&) {
        status = search.nodes > node_limit ? "node_limit" : "timeout";
    } catch (const std::bad_alloc&) {
        status = "memory_limit";
        state = 0;
        winner = -1;
        moves.clear();
        proof.reset();
        complete.reset();
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
    std::cout << "{\"status\":\"" << status << "\",\"state\":" << state
              << ",\"winner\":" << winner << ",\"nodes\":" << search.nodes
              << ",\"microseconds\":" << us << ",\"moves\":";
    printMoves(moves);
    if (quiet_win && state > 0) std::cout << ",\"quiet_extension\":true";
    if (!proof_limit.empty()) std::cout << ",\"proof_limit\":\"" << proof_limit << '"';
    if (export_proof) {
        std::cout << ",\"proof_tree\":";
        if (complete_root >= 0) complete->print(complete_root, history, winner, target);
        else if (proof) printProof(*proof, history, winner, target);
        else std::cout << "null";
    }
    std::cout << "}\n" << std::flush;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        bool export_proof = false, export_dag = false, expand_root = false, rank_moves = false;
        int quiet_width = 0, quiet_depth = 1, preferred = -1, fixed_attacker = -1;
        int positional_argc = argc;
        while (positional_argc > 4) {
            const std::string_view option = argv[positional_argc - 1];
            if (option == "--proof-tree") export_proof = true;
            else if (option == "--proof-dag") export_proof = export_dag = true;
            else if (option == "--expand-root") expand_root = true;
            else if (option == "--rank-moves") rank_moves = true;
            else if (option == "--attacker=black") fixed_attacker = black;
            else if (option == "--attacker=white") fixed_attacker = 1 - black;
            else if (option.starts_with("--quiet=")) quiet_width = std::stoi(std::string(option.substr(8)));
            else if (option.starts_with("--quiet-depth="))
                quiet_depth = std::stoi(std::string(option.substr(14)));
            else if (option.starts_with("--prefer=")) preferred = parseSquare(option.substr(9));
            else break;
            --positional_argc;
        }
        if (positional_argc != 4 && positional_argc != 5)
            throw std::invalid_argument(std::string("Usage: ") + argv[0] + " DEPTH CASE_MS TARGET_PLIES [NODE_LIMIT] "
                                        "[--proof-tree|--proof-dag] [--quiet=WIDTH] [--quiet-depth=DEPTH] "
                                        "[--prefer=MOVE] [--expand-root] [--rank-moves] [--attacker=black|white]");
        const int depth = std::stoi(argv[1]);
        const int timeout = std::stoi(argv[2]);
        const int target = std::stoi(argv[3]);
        const auto node_limit = positional_argc == 5 ? std::stoull(argv[4]) : 400000;
        if (depth < 1 || depth > 31 || timeout < 0 || target < 1 || target > 225 ||
            node_limit < 1 || node_limit > 8000000 || quiet_width < 0 || quiet_width > 225 ||
            quiet_depth < 1 || quiet_depth > 3 ||
            (fixed_attacker == 1 - black && quiet_width) ||
            (!quiet_width && (preferred >= 0 || quiet_depth != 1 || expand_root)))
            throw std::invalid_argument("invalid search bounds");
        for (std::string line; std::getline(std::cin, line);) {
            std::istringstream stream(line);
            std::vector<int> history;
            for (std::string token; stream >> token;) history.push_back(parseSquare(token));
            if (rank_moves) {
                BoardStrokes board;
                const Layout layout(history, board);
                std::cout << "{\"moves\":";
                printMoves(rankedLegalMoves(board, layout.hand));
                std::cout << "}\n" << std::flush;
                continue;
            }
            solve(history, depth, timeout, target, node_limit, export_proof, export_dag, quiet_width,
                  quiet_depth, preferred, expand_root, fixed_attacker);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
