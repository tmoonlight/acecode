// Adapted from the QR Code generator library of Project Nayuki (MIT License),
// https://www.nayuki.io/page/qr-code-generator-library, cut down to what a
// pairing code needs: one text, level M, no segments to choose from.
#include "qr_code.hpp"
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace acecode::daemon {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr std::string_view letters = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
constexpr int versions = 40;
// Level M, by version: check codewords of a block, and blocks.
constexpr int checks[versions + 1] = {0, 10,16,26,18,24,16,18,22,22,26, 30,22,22,24,24,28,28,26,26,26,
                                      26,28,28,28,28,28,28,28,28,28, 28,28,28,28,28,28,28,28,28,28};
constexpr int blocks[versions + 1] = {0, 1,1,1,2,2,4,4,4,5,5, 5,8,9,9,10,10,11,13,14,16,
                                      17,17,18,20,21,23,25,26,28,29, 31,33,35,37,38,40,43,45,47,49};

// Modules left for codewords, everything fixed taken off.
int capacity(int version) {
    int modules = (16 * version + 128) * version + 64;
    if (version >= 2) {
        const int lines = version / 7 + 2;
        modules -= (25 * lines - 10) * lines - 55;
        if (version >= 7) modules -= 36;
    }
    return modules / 8;
}

// Centers of the alignment patterns, the same on both axes.
std::vector<int> alignment(int version, int size) {
    if (version == 1) return {};
    const int lines = version / 7 + 2;
    const int step = (version * 8 + lines * 3 + 5) / (lines * 4 - 4) * 2;
    std::vector<int> centers(static_cast<size_t>(lines),6);
    for (int i = lines - 1, at = size - 7; i > 0; --i, at -= step) centers[static_cast<size_t>(i)] = at;
    return centers;
}

struct Bits {
    std::vector<bool> all;
    void add(unsigned value, int count) {
        while (count-- > 0) all.push_back((value >> count & 1) != 0);
    }
};

// The text with its header, in the denser alphabet when that spells it.
Bits encode(const std::string& text, int version) {
    Bits bits;
    const auto length = static_cast<unsigned>(text.size());
    if (text.find_first_not_of(letters) == std::string::npos) {
        const auto value = [&text](size_t i) { return static_cast<unsigned>(letters.find(text[i])); };
        bits.add(2,4);
        bits.add(length,version < 10 ? 9 : version < 27 ? 11 : 13);
        for (size_t i = 0; i + 1 < text.size(); i += 2) bits.add(45 * value(i) + value(i + 1),11);
        if (text.size() % 2) bits.add(value(text.size() - 1),6);
    } else {
        bits.add(4,4);
        bits.add(length,version < 10 ? 8 : 16);
        for (const char c : text) bits.add(static_cast<uint8_t>(c),8);
    }
    return bits;
}

// Product in GF(2^8), modulus 0x11D.
uint8_t multiply(uint8_t x, uint8_t y) {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return static_cast<uint8_t>(z);
}

// Reed-Solomon generator polynomial, highest power left out.
Bytes generator(int degree) {
    Bytes result(static_cast<size_t>(degree));
    result.back() = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (size_t j = 0; j < result.size(); ++j) {
            result[j] = multiply(result[j],root);
            if (j + 1 < result.size()) result[j] ^= result[j + 1];
        }
        root = multiply(root,2);
    }
    return result;
}
Bytes remainder(const Bytes& data, const Bytes& divisor) {
    Bytes result(divisor.size());
    for (const uint8_t byte : data) {
        const uint8_t factor = byte ^ result.front();
        result.erase(result.begin());
        result.push_back(0);
        for (size_t i = 0; i < result.size(); ++i) result[i] ^= multiply(divisor[i],factor);
    }
    return result;
}

// Splits the data into blocks, adds their check codewords and interleaves all.
Bytes protect(const Bytes& data, int version) {
    const auto total = static_cast<size_t>(capacity(version)), count = static_cast<size_t>(blocks[version]),
               check = static_cast<size_t>(checks[version]);
    const size_t shorter = count - total % count, longest = total / count - check + 1;
    const auto divisor = generator(checks[version]);
    std::vector<Bytes> parts, tails;
    for (size_t i = 0, at = 0; i < count; ++i) {
        const size_t length = longest - (i < shorter ? 1 : 0);
        parts.emplace_back(data.begin() + static_cast<std::ptrdiff_t>(at),data.begin() + static_cast<std::ptrdiff_t>(at + length));
        tails.push_back(remainder(parts.back(),divisor));
        at += length;
    }
    Bytes result;
    for (size_t i = 0; i < longest; ++i)
        for (const auto& part : parts) if (i < part.size()) result.push_back(part[i]);
    for (size_t i = 0; i < check; ++i)
        for (const auto& tail : tails) result.push_back(tail[i]);
    return result;
}
} // namespace

QrCode::QrCode(const std::string& text) {
    size_t room = 0;
    Bits bits;
    for (version_ = 1; version_ <= versions; ++version_) {
        room = 8 * static_cast<size_t>(capacity(version_) - checks[version_] * blocks[version_]);
        bits = encode(text,version_);
        if (bits.all.size() <= room) break;
    }
    if (version_ > versions) throw std::length_error("text too long for a QR code");
    bits.add(0,static_cast<int>(std::min<size_t>(4,room - bits.all.size())));
    bits.add(0,static_cast<int>((8 - bits.all.size() % 8) % 8));
    for (unsigned pad = 0xEC; bits.all.size() < room; pad ^= 0xEC ^ 0x11) bits.add(pad,8);
    Bytes data(room / 8);
    for (size_t i = 0; i < bits.all.size(); ++i) data[i / 8] |= static_cast<uint8_t>(bits.all[i] << (7 - i % 8));

    size_ = version_ * 4 + 17;
    cells_.assign(static_cast<size_t>(size_) * size_,0);
    fixed_ = cells_;
    patterns();
    place(protect(data,version_));
    int best = 0, lowest = INT_MAX;
    for (int mask = 0; mask < 8; ++mask) {
        flip(mask);
        format(mask);
        if (const int score = penalty(); score < lowest) {
            best = mask;
            lowest = score;
        }
        flip(mask); // Takes the mask off again.
    }
    flip(best);
    format(best);
}

void QrCode::fix(int x, int y, bool dark) {
    cells_[index(x,y)] = dark;
    fixed_[index(x,y)] = 1;
}

void QrCode::patterns() {
    for (int i = 0; i < size_; ++i) {
        fix(6,i,i % 2 == 0);
        fix(i,6,i % 2 == 0);
    }
    for (const auto& [cx, cy] : {std::pair{3,3},std::pair{size_ - 4,3},std::pair{3,size_ - 4}}) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int ring = std::max(std::abs(dx),std::abs(dy)), x = cx + dx, y = cy + dy;
                if (x >= 0 && y >= 0 && x < size_ && y < size_) fix(x,y,ring != 2 && ring != 4);
            }
        }
    }
    const auto centers = alignment(version_,size_);
    for (const int cy : centers) {
        for (const int cx : centers) {
            // The three corners with a finder pattern have none.
            if ((cx == 6 && cy == 6) || (cx == 6 && cy == size_ - 7) || (cx == size_ - 7 && cy == 6)) continue;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) fix(cx + dx,cy + dy,std::max(std::abs(dx),std::abs(dy)) != 1);
        }
    }
    format(0); // Takes the place, the mask is not known yet.
    if (version_ < 7) return;
    int rest = version_;
    for (int i = 0; i < 12; ++i) rest = (rest << 1) ^ ((rest >> 11) * 0x1F25);
    const int bits = version_ << 12 | rest;
    for (int i = 0; i < 18; ++i) {
        const int a = size_ - 11 + i % 3, b = i / 3;
        fix(a,b,(bits >> i & 1) != 0);
        fix(b,a,(bits >> i & 1) != 0);
    }
}

// Level and mask, written twice. Level M is 0.
void QrCode::format(int mask) {
    int rest = mask;
    for (int i = 0; i < 10; ++i) rest = (rest << 1) ^ ((rest >> 9) * 0x537);
    const int bits = (mask << 10 | rest) ^ 0x5412;
    const auto bit = [bits](int i) { return (bits >> i & 1) != 0; };
    for (int i = 0; i < 6; ++i) fix(8,i,bit(i));
    fix(8,7,bit(6));
    fix(8,8,bit(7));
    fix(7,8,bit(8));
    for (int i = 9; i < 15; ++i) fix(14 - i,8,bit(i));
    for (int i = 0; i < 8; ++i) fix(size_ - 1 - i,8,bit(i));
    for (int i = 8; i < 15; ++i) fix(8,size_ - 15 + i,bit(i));
    fix(8,size_ - 8,true);
}

// Pairs of columns from the right, up and down in turn, around the patterns.
void QrCode::place(const std::vector<uint8_t>& codewords) {
    size_t i = 0;
    for (int right = size_ - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        const bool up = ((right + 1) & 2) == 0;
        for (int step = 0; step < size_; ++step) {
            for (int x = right; x >= right - 1; --x) {
                const int y = up ? size_ - 1 - step : step;
                if (fixed_[index(x,y)] || i >= codewords.size() * 8) continue;
                cells_[index(x,y)] = codewords[i / 8] >> (7 - i % 8) & 1;
                ++i;
            }
        }
    }
}

void QrCode::flip(int mask) {
    for (int y = 0; y < size_; ++y) {
        for (int x = 0; x < size_; ++x) {
            bool hit = false;
            switch (mask) {
            case 0: hit = (x + y) % 2 == 0; break;
            case 1: hit = y % 2 == 0; break;
            case 2: hit = x % 3 == 0; break;
            case 3: hit = (x + y) % 3 == 0; break;
            case 4: hit = (x / 3 + y / 2) % 2 == 0; break;
            case 5: hit = x * y % 2 + x * y % 3 == 0; break;
            case 6: hit = (x * y % 2 + x * y % 3) % 2 == 0; break;
            default: hit = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
            }
            if (hit && !fixed_[index(x,y)]) cells_[index(x,y)] ^= 1;
        }
    }
}

// How hard the picture is to read, by the rules of the standard.
int QrCode::penalty() const {
    int score = 0, black = 0;
    for (const bool across : {true,false}) {
        for (int line = 0; line < size_; ++line) {
            const auto at = [&](int i) { return across ? dark(i,line) : dark(line,i); };
            int run = 0;
            unsigned window = 0;
            for (int i = 0; i < size_; ++i) {
                run = i && at(i) == at(i - 1) ? run + 1 : 1;
                if (run == 5) score += 3;
                else if (run > 5) ++score;
                window = (window << 1 | (at(i) ? 1u : 0u)) & 0x7FF;
                // Looks like a finder pattern with its light side.
                if (i >= 10 && (window == 0x5D0 || window == 0x05D)) score += 40;
            }
        }
    }
    for (int y = 0; y < size_; ++y) {
        for (int x = 0; x < size_; ++x) {
            const bool self = dark(x,y);
            black += self;
            if (x + 1 < size_ && y + 1 < size_ && self == dark(x + 1,y) && self == dark(x,y + 1) &&
                self == dark(x + 1,y + 1)) score += 3;
        }
    }
    const int total = size_ * size_;
    return score + std::abs(black * 20 - total * 10) / total * 10;
}

std::vector<std::string> QrCode::lines(int columns, int rows) const {
    // Exact black and white. Themes give the basic colors other values.
    static constexpr const char* white = "\x1b[38;5;16;48;5;231m";
    static constexpr const char* black = "\x1b[38;5;231;48;5;16m";
    const auto draw = [this](int margin, bool half) {
        std::vector<std::string> out;
        for (int y = -margin; y < size_ + margin; y += half ? 2 : 1) {
            std::string line = white;
            bool on_black = false;
            for (int x = -margin; x < size_ + margin; ++x) {
                if (dark(x,y) != on_black) line += (on_black = !on_black) ? black : white;
                line += !half ? "  " : dark(x,y) == dark(x,y + 1) ? " " : u8"\u2584";
            }
            out.push_back(line + "\x1b[0m");
        }
        return out;
    };
    // The message and the cursor need two more rows. A narrower margin still
    // scans, and makes the code fit a window of 30 rows.
    for (const int margin : {4,2}) {
        const int side = size_ + 2 * margin;
        if (2 * side <= columns && side + 2 <= rows) return draw(margin,false);
    }
    // Only the lower half block. The console fonts of Chinese Windows have no
    // upper one and draw a hollow box instead.
    return draw(4,true);
}
} // namespace acecode::daemon
