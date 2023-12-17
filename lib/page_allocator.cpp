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

#include "lib/page_allocator.hpp"

#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <memory>

#include "lib/mode.hpp"

namespace osprey::lib {
    class PageAllocator {
    public:
        PageAllocator() {
            /* Sanity-check the page size. */
            long detected_page_size = sysconf(_SC_PAGESIZE);
            if (detected_page_size != page_size) {
                osprey_fail("detected page size is not the expected value");
            }

            /*
             * Reserve the entire mapping up front. Guarantees that the
             * kernel won't use this part of the address space to satisfy
             * any other allocation.
             */
            this->memory_region = mmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                                       content_oblivious_memory_region_size, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
            if (this->memory_region == MAP_FAILED) {
                osprey_fail_perror("mmap");
            }

            assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);

            this->next_page_to_allocate = content_oblivious_memory_region_base;
        }

        virtual ~PageAllocator() {
            int rv = munmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                            content_oblivious_memory_region_size);
            if (rv != 0) {
                osprey_fail_perror("munmap");
            }
        }

        virtual void* allocate_pages(std::size_t num_pages) = 0;

        void drop_pages(void* ptr, std::size_t num_pages) {
            if (madvise(ptr, num_pages * page_size, MADV_DONTNEED) == -1) {
                osprey_fail_perror("madvise(MADV_DONTNEED)");
            }
        }

    protected:
        void* memory_region;
        std::uintptr_t next_page_to_allocate;
    };

    class RegularPageAllocator final : public PageAllocator {
    public:
        void* allocate_pages(std::size_t num_pages) override {
            void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

            void* result = mmap(reinterpret_cast<void*>(this->next_page_to_allocate), num_pages * page_size,
                                PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (result == MAP_FAILED) {
                osprey_fail_perror("allocate_regular_page -> mmap");
            }
            assert(result == reinterpret_cast<void*>(this->next_page_to_allocate));
            this->next_page_to_allocate += num_pages * page_size;

            return rv;
        }
    };

    class SpeculativePageAllocator final : public PageAllocator {
    public:
        SpeculativePageAllocator() {
            this->aliased_page_fd = memfd_create("osprey_aliased_page", 0);
            if (this->aliased_page_fd == -1) {
                osprey_fail_perror("memfd_create");
            }

            int rv = ftruncate(this->aliased_page_fd, page_size);
            if (rv != 0) {
                osprey_fail_perror("ftruncate");
            }
        }

        virtual ~SpeculativePageAllocator() {
            int rv = close(this->aliased_page_fd);
            if (rv != 0) {
                osprey_fail_perror("close");
            }
        }

        void* allocate_pages(std::size_t num_pages) override {
            void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

            for (std::size_t i = 0; i != num_pages; i++) {
                void* result =
                    mmap(reinterpret_cast<void*>(this->next_page_to_allocate), page_size, PROT_READ | PROT_WRITE,
                         MAP_SHARED_VALIDATE | MAP_FIXED | MAP_LOCKED | MAP_NORESERVE, this->aliased_page_fd, 0);
                if (result == MAP_FAILED) {
                    osprey_fail_perror("allocate_aliased_page -> mmap");
                }
                assert(result == reinterpret_cast<void*>(this->next_page_to_allocate));
                this->next_page_to_allocate += page_size;
            }

            return rv;
        }

    private:
        int aliased_page_fd;
    };

    static std::unique_ptr<PageAllocator> create_page_allocator() {
        if (is_speculative_mode()) {
            return std::make_unique<SpeculativePageAllocator>();
        } else {
            return std::make_unique<RegularPageAllocator>();
        }
    }

    static std::unique_ptr<PageAllocator> page_allocator = create_page_allocator();

    void* content_oblivious_page_allocate(std::size_t num_pages) {
        return page_allocator->allocate_pages(num_pages);
    }

    void content_oblivious_page_drop(void* ptr, std::size_t num_pages) {
        page_allocator->drop_pages(ptr, num_pages);
    }
}
