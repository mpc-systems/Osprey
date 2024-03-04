/*
 * Copyright (C) 2024 The Osprey Authors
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

#include "util/address.hpp"

#include <sys/uio.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace osprey::util {
    AddressVectorizer::AddressVectorizer(std::size_t initial_capacity) {
        this->vectorized.reserve(initial_capacity);
    }

    bool AddressVectorizer::add_range(void* address, std::size_t length) {
        if (this->vectorized.empty()) {
            goto new_entry;
        } else {
            struct iovec& current = this->vectorized.back();
            const std::uint8_t* base_ptr = reinterpret_cast<std::uint8_t*>(current.iov_base);
            const std::uint8_t* address_ptr = reinterpret_cast<std::uint8_t*>(address);
            if (address_ptr >= base_ptr && address_ptr <= base_ptr + current.iov_len) {
                current.iov_len = std::max(current.iov_len, (address_ptr - base_ptr) + length);
            } else if (address_ptr < base_ptr && address_ptr + length >= base_ptr) {
                current.iov_base = address;
                current.iov_len = std::max((base_ptr - address_ptr) + current.iov_len, length);
            } else {
                goto new_entry;
            }
        }

        return false;

    new_entry:
        struct iovec& new_entry = this->vectorized.emplace_back();
        new_entry.iov_base = address;
        new_entry.iov_len = length;
        return true;
    }
}
