/*
 * Copyright (C) 2023 The Osprey Authors
 * All rights reserved.
 *
 * This file is part of Osprey.
 *
 * Osprey is free software: you can redistribute it and/or modify it under the
 * terms of the GNU Lesser General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version.
 *
 * Osprey is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with Osprey. If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef OSPREY_LIB_PAGE_HPP_
#define OSPREY_LIB_PAGE_HPP_

#include <cstddef>
#include <cstdint>

namespace osprey::lib {
    constexpr const std::size_t page_shift = 12;
    constexpr const std::size_t page_size = static_cast<std::size_t>(1) << page_shift;
    constexpr const std::uintptr_t page_offset_mask = static_cast<std::uintptr_t>(page_size) - 1;
    constexpr const std::uintptr_t page_base_mask = ~page_offset_mask;

    constexpr static inline std::uintptr_t page_number(std::uintptr_t address) {
        return address >> page_shift;
    }

    static inline std::uintptr_t page_number(const void* address) {
        return page_number(reinterpret_cast<std::uintptr_t>(address));
    }

    constexpr static inline std::uintptr_t page_offset(std::uintptr_t address) {
        return address & page_offset_mask;
    }

    static inline std::uintptr_t page_offset(const void* address) {
        return page_offset(reinterpret_cast<std::uintptr_t>(address));
    }

    constexpr static inline std::uintptr_t page_address(std::uintptr_t page_number) {
        return page_number >> page_shift;
    }

    constexpr static inline std::uintptr_t page_base(std::uintptr_t address) {
        return address & page_base_mask;
    }

    static inline std::uintptr_t page_base(const void* address) {
        return page_base(reinterpret_cast<std::uintptr_t>(address));
    }
}

#endif
