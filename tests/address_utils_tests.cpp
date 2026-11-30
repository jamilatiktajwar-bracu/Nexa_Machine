#include "nexa/address_utils.hpp"

#include <cstdint>
#include <iostream>
#include <limits>

int main() {
    constexpr std::uint64_t maxAddress =
        std::numeric_limits<std::uint16_t>::max();
    constexpr std::size_t fullAddressSpace =
        static_cast<std::size_t>(maxAddress) + 1;

    if (!nexa::isAddressableRamAddress(0, 1) ||
        !nexa::isAddressableRamAddress(maxAddress, fullAddressSpace) ||
        nexa::isAddressableRamAddress(1, 1) ||
        nexa::isAddressableRamAddress(maxAddress, maxAddress) ||
        nexa::isAddressableRamAddress(maxAddress + 1, fullAddressSpace) ||
        nexa::isAddressableRamAddress(65536, 131072)) {
        std::cerr << "16-bit guest RAM address boundary validation failed\n";
        return 1;
    }

    std::cout << "16-bit guest RAM address boundary tests passed\n";
    return 0;
}
