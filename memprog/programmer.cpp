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

#include "memprog/programmer.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>

#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "memprog/watcher.hpp"

namespace osprey::memprog {
    MemoryProgrammer::MemoryProgrammer(int target_process_fd, PageFaultWatcher& page_fault_watcher)
        : target_fd(target_process_fd), watcher(page_fault_watcher) {
        this->pagemap_fd = open("/proc/self/pagemap", O_RDONLY);
        if (this->pagemap_fd == -1) {
            throw std::system_error(errno, std::generic_category(), "open(\"/proc/self/pagemap\", O_RDONLY)");
        }
    }

    MemoryProgrammer::~MemoryProgrammer() {
        if (close(this->pagemap_fd) != 0) {
            lib::osprey_fail_perror("close(pagemap)");
        }
    }

    bool MemoryProgrammer::is_mapped(std::uintptr_t address) {
        std::uint64_t pagemap_entry;
        off_t offset = static_cast<off_t>(lib::page_number(address)) * sizeof(pagemap_entry);

        /*
         * https://www.kernel.org/doc/Documentation/vm/pagemap.txt says,
         * "Reading from any of the files will return -EINVAL if you are not
         * starting the read on an 8-byte boundary (e.g., if you sought an odd
         * number of bytes into the file), or if the size of the read is not a
         * multiple of 8 bytes." Based on this, it seems that there won't be
         * any short reads for a read of 8 bytes, as there would be no way to
         * recover from one.
         */
        ssize_t rv = pread64(this->pagemap_fd, reinterpret_cast<void*>(&pagemap_entry), sizeof(pagemap_entry), offset);
        if (rv != sizeof(pagemap_entry)) {
            throw std::system_error(errno, std::generic_category(), "pread64(pagemap)");
        }

        /* Present bit is MSB. */
        return (pagemap_entry >> 63) != 0;
    }

    void MemoryProgrammer::unmap_page(std::uintptr_t page_address) {
        if (this->target_fd == -1) {
            if (madvise(reinterpret_cast<void*>(page_address), lib::page_size, MADV_PAGEOUT) != 0) {
                throw std::system_error(errno, std::generic_category(), "madvise(MADV_PAGEOUT)");
            }
        } else {
            struct iovec iov;
            iov.iov_base = reinterpret_cast<void*>(page_address);
            iov.iov_len = lib::page_size;

            if (syscall(SYS_process_madvise, this->target_fd, &iov, static_cast<std::size_t>(1), MADV_PAGEOUT, 0) !=
                lib::page_size) {
                throw std::system_error(errno, std::generic_category(), "syscall(SYS_process_madvise)");
            }
        }
    }
}
