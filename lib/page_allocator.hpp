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

#ifndef OSPREY_LIB_PAGE_ALLOCATOR_HPP_
#define OSPREY_LIB_PAGE_ALLOCATOR_HPP_

#include <sys/uio.h>

#include <cstdint>
#include <cstdlib>

#include "lib/page.hpp"
#include "util/stats.hpp"

namespace osprey::lib {
    constexpr const std::uintptr_t content_oblivious_memory_region_base = UINT64_C(0x0000620000000000);
    constexpr const std::size_t content_oblivious_memory_region_size = UINT64_C(1) << 40;

    /**
     * @brief Allocates pages contiguous in a region of the virtual address
     * space dedicated for content-oblivious data.
     *
     * @param num_pages The number of pages to allocate.
     * @return A pointer to the first allocated page, or nullptr on failure.
     *
     */
    void* content_oblivious_page_allocate(std::size_t num_pages);

    /**
     * @brief Drops the contents of pages allocated with
     * `content_oblivious_page_allocate`, temporariliy freeing them and
     * reinitializing them upon the next access.
     *
     * @param ptr The pointer of the first page whose contents to drop.
     * @param num_pages The number of pages whose contents to drop.
     *
     */
    void content_oblivious_page_drop(void* ptr, std::size_t num_pages);

    /**
     * @brief An RAII type that pauses userspace handling of page faults
     * in content-oblivious memory while in scope.
     *
     */
    class ContentObliviousFaultWatcherPause {
    public:
        ContentObliviousFaultWatcherPause(const struct iovec* iov, std::size_t count);
        ContentObliviousFaultWatcherPause(std::uintptr_t all_pages_except);
        ~ContentObliviousFaultWatcherPause();

    private:
        void pause_watching();
        void unpause_watching();

        const struct iovec* pause_iov;
        std::size_t pause_iov_count;

        struct iovec pause_iov_ranges[2];

        static util::DisjointLatencyStreamStats pause_stats;
        static util::DisjointLatencyStreamStats unpause_stats;
    };
}

#endif
