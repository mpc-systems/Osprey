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

#include "lib/allocator.hpp"

#include <cstdlib>

namespace osprey::lib {
    void content_oblivious_allocator_init(bool maintain_contents) {
        /* TODO */
    }

    void* content_oblivious_malloc(std::size_t size) {
        /* TODO */
        return std::malloc(size);
    }

    void content_oblivious_free(void* ptr) {
        /* TODO */
        std::free(ptr);
    }

    void* content_oblivious_calloc(std::size_t num_members, std::size_t size) {
        /* TODO */
        return std::calloc(num_members, size);
    }

    void* content_oblivious_realloc(void* ptr, std::size_t size) {
        /* TODO */
        return std::realloc(ptr, size);
    }
}
