#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace nexa {

// RAM APIs address bytes through a 16-bit guest address even when a profile
// reserves a larger host-side RAM buffer. Validate before narrowing.
constexpr bool isAddressableRamAddress(std::uint64_t address,
                                       std::size_t ramBytes) noexcept {
    return address <= std::numeric_limits<std::uint16_t>::max() &&
           address < ramBytes;
}

} // namespace nexa
