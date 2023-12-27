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

#include "memprog/extractor.hpp"

#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <system_error>
#include <vector>

#include "lib/page_allocator.hpp"
#include "memprog/handler.hpp"

namespace osprey::memprog {
    MicrosetExtractor::MicrosetExtractor(int target_process_fd, std::size_t microset_size, AccessHandler& next_handler)
        : target_fd(target_process_fd), max_microset_size(microset_size), next(next_handler) {
        assert(microset_size != 0);
        this->current_microset.reserve(microset_size);
    }

    void MicrosetExtractor::handle_access(std::uintptr_t page_address) {
        assert(this->current_microset.size() <= this->max_microset_size);
        if (this->current_microset.size() == this->max_microset_size) {
            this->drain_microset();
        }

        /* We're doing this defensively, just in case the argument isn't page-aligned already. */
        static constexpr const std::uintptr_t page_align_mask = ~static_cast<std::uintptr_t>(lib::page_size - 1);
        std::uintptr_t page_address_aligned = page_address & page_align_mask;

        assert(std::find_if(this->current_microset.begin(), this->current_microset.end(),
                            [this, page_address_aligned](const struct iovec& iov) -> bool {
                                iov.iov_base == reinterpret_cast<void*>(page_address_aligned);
                            }) == this->current_microset.end());

        struct iovec& entry = this->current_microset.emplace_back();
        entry.iov_base = reinterpret_cast<void*>(page_address_aligned);
        entry.iov_len = lib::page_size;

        /* Write out the page address. */
        this->next.handle_access(page_address_aligned);
    }

    void MicrosetExtractor::finish() {
        /*
         * Don't draim the microset here; process_madvise yields ESRCH if the process has
         * exited, even if it has not been waited on.
         */
        this->next.finish();
    }

    void MicrosetExtractor::drain_microset() {
        if (this->current_microset.size() != 0) {
            if (this->target_fd == -1) {
                for (std::size_t i = 0; i != this->current_microset.size(); i++) {
                    struct iovec& iov = this->current_microset[i];
                    if (madvise(iov.iov_base, iov.iov_len, MADV_DONTNEED) == -1) {
                        throw std::system_error(errno, std::generic_category(), "madvise(MADV_DONTNEED)");
                    }
                }
            } else {
                ssize_t rv = syscall(SYS_process_madvise, this->target_fd, this->current_microset.data(),
                                     this->current_microset.size(), MADV_DONTNEED, 0);
                if (rv == -1) {
                    throw std::system_error(errno, std::generic_category(), "syscall(SYS_process_madvise)");
                }
                assert(rv == this->current_microset.size() * lib::page_size);
            }
            this->current_microset.clear();
        }
    }
}
