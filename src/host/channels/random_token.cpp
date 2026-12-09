#include "random_token.hpp"

#include <random>
#include <sstream>

namespace acecode::channels {

std::string random_hex_token() {
    std::random_device rd;
    std::ostringstream oss;
    oss << std::hex;
    for (int i = 0; i < 4; ++i) {
        oss.width(8);
        oss.fill('0');
        oss << rd();
    }
    return oss.str();
}

} // namespace acecode::channels
