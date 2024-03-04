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

#ifndef OSPREY_UTIL_ADDRESS_HPP_
#define OSPREY_UTIL_ADDRESS_HPP_

#include <sys/uio.h>

#include <cstdint>
#include <cstdlib>
#include <tuple>
#include <vector>

namespace osprey::util {
    class AddressVectorizer {
    public:
        AddressVectorizer(std::size_t initial_capacity = 1024);

        bool add_range(void* address, std::size_t length);

        inline std::tuple<const struct iovec*, std::size_t> get_vector() const {
            return std::make_tuple(this->vectorized.data(), this->vectorized.size());
        }

        inline void clear() {
            this->vectorized.clear();
        }

    private:
        std::vector<struct iovec> vectorized;
    };
}

#endif
