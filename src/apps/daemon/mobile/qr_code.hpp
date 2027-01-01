#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace acecode::daemon {
// The smallest QR code (ISO/IEC 18004) that holds a text, error correction
// level M. Adapted from the QR Code generator library of Project Nayuki, MIT
// License, see THIRD-PARTY-NOTICES.
class QrCode {
public:
    explicit QrCode(const std::string& text); // Throws when nothing holds it.
    int size() const { return size_; }
    bool dark(int x, int y) const { // False around the code.
        return x >= 0 && y >= 0 && x < size_ && y < size_ && cells_[index(x,y)];
    }
    // For a terminal of this size, with the light margin scanners need. Sets
    // its colors itself, whatever the theme is. Made of colored spaces, which
    // no font can spoil. Half as high and wide, with half blocks, when that
    // does not fit or the size is unknown (0).
    std::vector<std::string> lines(int columns = 0, int rows = 0) const;
private:
    size_t index(int x, int y) const { return static_cast<size_t>(y) * size_ + x; }
    void fix(int x, int y, bool dark);
    void patterns();
    void format(int mask);
    void place(const std::vector<uint8_t>& codewords);
    void flip(int mask);
    int penalty() const;

    int version_ = 1, size_ = 21;
    std::vector<char> cells_;
    std::vector<char> fixed_; // Patterns, which carry no data and no mask.
};
} // namespace acecode::daemon
