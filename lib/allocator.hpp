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

#ifndef OSPREY_LIB_ALLOCATOR_HPP_
#define OSPREY_LIB_ALLOCATOR_HPP_

#include <cstdint>
#include <cstdlib>

namespace osprey::lib {
    static constexpr bool const slab_allocator_debug = true;

    struct AllocatorStats {
        std::uint64_t num_slab_stores;
        std::uint64_t num_slabs;
        std::uint64_t slab_store_metadata_size;
        std::uint64_t slab_metadata_size;
        std::uint64_t num_slab_pages_allocated;
        std::uint64_t num_slab_bytes_allocated;
        std::uint64_t total_pages_allocated;
        std::uint64_t total_bytes_allocated;
        std::uint64_t actual_bytes_needed;

        std::uint64_t total_bytes_used() {
            return slab_store_metadata_size + slab_metadata_size + total_bytes_allocated;
        };
        double memory_efficiency() {
            return static_cast<double>(this->total_bytes_used()) / actual_bytes_needed;
        };
    };

    /**
     * @brief Allocates memory in a region of the virtual address space
     * dedicated for content-oblivious data.
     *
     * @param size The number of bytes to allocate.
     * @return A pointer to the allocated space, or nullptr on failure.
     */
    void* content_oblivious_malloc(std::size_t size);

    /**
     * @brief Frees space allocated with `content_oblivious_malloc`.
     *
     * @param ptr A pointer to the allocated space to free.
     */
    void content_oblivious_free(void* ptr);

    /**
     * @brief Allocates space in a region of the virtual address space
     * dedicated for content-oblivious data, and clears the memory if the
     * allocator is configured to maintain its contents.
     *
     * @param num_members Number of elements for which to allocate space.
     * @param size The size of each element.
     * @return A pointer to the allocated space, or nullptr on failure.
     */
    void* content_oblivious_calloc(std::size_t num_members, std::size_t size);

    /**
     * @brief Changes the size of an allocation from the content-oblivious
     * region of the virtual address space.
     *
     * @param ptr A pointer to the allocated space to resize.
     * @param size The desired size of the allocated space.
     * @return A pointer to the resized allocation, or nullptr on failure.
     */
    void* content_oblivious_realloc(void* ptr, std::size_t size);

    /**
     * @brief Provides memory efficiency statistics for the allocator.
     *
     * @param stats An AllocatorStats object.
     */
    void get_allocator_stats(osprey::lib::AllocatorStats& stats);
}

#endif
