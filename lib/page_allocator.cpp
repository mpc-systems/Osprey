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

#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <system_error>
#include <thread>

#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "memprog/handler.hpp"
#include "memprog/programmer.hpp"
#include "memprog/tracer.hpp"
#include "memprog/watcher.hpp"

namespace osprey::lib {
    static void check_page_size() {
        /* Sanity-check the page size. */
        long detected_page_size = sysconf(_SC_PAGESIZE);
        if (detected_page_size != page_size) {
            osprey_fail("detected page size is not the expected value");
        }
    }

    class PageAllocator {
    public:
        PageAllocator() : next_page_to_allocate(content_oblivious_memory_region_base) {
            check_page_size();

            const Environment& env = Environment::get();
            if (env.is_programmed_mode() || env.is_speculative_mode()) {
                try {
                    if (env.is_programmed_mode()) {
                        if (env.get_programming_algorithm() == ProgrammingAlgorithm::Parent) {
                            this->watcher = std::make_unique<memprog::PageFaultWatcher>("Programmed ", false);
                            /*
                             * Nothing wrong with sending it to the parent
                             * here, but it was more convenient to just spawn
                             * the thread and do it there.
                             */
                        } else {
                            this->watcher = std::make_unique<memprog::PageFaultWatcher>("Programmed ", true);
                        }
                    } else {
                        this->watcher = std::make_unique<memprog::PageFaultWatcher>("Speculative ", true);
                    }
                } catch (std::system_error& se) {
                    osprey_fail(se.what());
                }
            }
        }

        virtual ~PageAllocator() {
        }

        virtual void* allocate_pages(std::size_t num_pages) = 0;

        void drop_pages(void* ptr, std::size_t num_pages) {
            if (madvise(ptr, num_pages * page_size, MADV_DONTNEED) == -1) {
                osprey_fail_perror("madvise(MADV_DONTNEED)");
            }
        }

        int get_fault_fd() {
            return this->watcher->get_userfaultfd_fd();
        }

        std::uintptr_t get_total_bytes_allocated() const {
            return this->next_page_to_allocate - content_oblivious_memory_region_base;
        }

        void pause_watching_faults() {
            this->pause_watching_faults(content_oblivious_memory_region_base, this->get_total_bytes_allocated());
        }

        void pause_watching_faults(std::uintptr_t address, std::size_t length) {
            try {
                this->watcher->unwatch_virtual_address_range(reinterpret_cast<void*>(address), length);
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

        void resume_watching_faults() {
            this->resume_watching_faults(content_oblivious_memory_region_base, this->get_total_bytes_allocated());
        }

        void resume_watching_faults(std::uintptr_t address, std::size_t length) {
            try {
                this->watcher->watch_virtual_address_range(reinterpret_cast<void*>(address), length);
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

    protected:
        void create_anonymous_mapping() {
            /*
             * Reserve the entire mapping up front. Guarantees that the
             * kernel won't use this part of the address space to satisfy
             * any other allocation.
             *
             * We need MAP_SHARED for userfaultfd to work.
             */
            this->memory_region = mmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                                       content_oblivious_memory_region_size, PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
            if (this->memory_region == MAP_FAILED) {
                osprey_fail_perror("mmap");
            }

            assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);
        }

        void unmap_region() {
            int rv = munmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                            content_oblivious_memory_region_size);
            if (rv != 0) {
                osprey_fail_perror("munmap");
            }
        }

        void* memory_region;
        std::uintptr_t next_page_to_allocate;
        std::unique_ptr<memprog::PageFaultWatcher> watcher;
    };

    class RegularPageAllocator final : public PageAllocator {
    public:
        RegularPageAllocator() {
            this->create_anonymous_mapping();

            if (Environment::get().is_programmed_mode()) {
                this->spawn_fault_handler_thread();
            }
        }

        virtual ~RegularPageAllocator() {
            if (Environment::get().is_programmed_mode()) {
                this->exit_fault_handler_thread();
            }

            this->unmap_region();
        }

        void* allocate_pages(std::size_t num_pages) override {
            void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

            // void* result = mmap(reinterpret_cast<void*>(this->next_page_to_allocate), num_pages * page_size,
            //                     PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            // if (result == MAP_FAILED) {
            //     osprey_fail_perror("allocate_regular_page -> mmap");
            // }
            // assert(result == reinterpret_cast<void*>(this->next_page_to_allocate));
            this->next_page_to_allocate += num_pages * page_size;

            if (this->watcher != nullptr) {
                try {
                    this->watcher->watch_virtual_address_range(rv, num_pages * page_size);
                } catch (std::system_error& se) {
                    osprey_fail(se.what());
                }
            }

            return rv;
        }

    private:
        void fault_handler_thread() {
            const Environment& env = Environment::get();

            try {
                std::unique_ptr<memprog::AccessHandler> tracer;
                switch (env.get_programming_algorithm()) {
                case ProgrammingAlgorithm::Unset:
                    return;
                case ProgrammingAlgorithm::WatchOnly: {
                    if (close(memprog_fd) != 0) {
                        osprey_fail_perror("close(memprog_fd)");
                    }
                    memprog::NoOpSinkHandler no_op_handler;
                    memprog::handle_page_faults(*this->watcher, this->fault_handler_exit_fd, no_op_handler);
                    break;
                }
                case ProgrammingAlgorithm::WatchDebug: {
                    if (close(memprog_fd) != 0) {
                        osprey_fail_perror("close(memprog_fd)");
                    }
                    memprog::NoOpSinkHandler no_op_handler;
                    memprog::DebugAccessHandler print_handler("Page Fault", no_op_handler);
                    memprog::handle_page_faults(*this->watcher, this->fault_handler_exit_fd, print_handler);
                    break;
                }
                case ProgrammingAlgorithm::Parent:
                    if (close(memprog_fd) != 0) {
                        osprey_fail_perror("close(memprog_fd)");
                    }
                    this->watcher->send_on_unix_socket(parent_comm_fd);
                    break;
                case ProgrammingAlgorithm::Buffered3PO: {
                    memprog::Buffered3POProgrammer buffered_3po_programmer(-1, memprog_fd, env.get_lookahead(),
                                                                           env.get_batch_size(), true);
                    program_memory_with_buffered_trace(*this->watcher, buffered_3po_programmer,
                                                       this->fault_handler_exit_fd);
                    break;
                }
                case ProgrammingAlgorithm::Unrecognized:
                default:
                    osprey_fail("unrecognized tracing algorithm");
                    break;
                }
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

        void spawn_fault_handler_thread() {
            this->fault_handler_exit_fd = eventfd(0, EFD_NONBLOCK);
            if (this->fault_handler_exit_fd == -1) {
                osprey_fail_perror("eventfd");
            }
            this->fault_handler = std::thread(&RegularPageAllocator::fault_handler_thread, this);
        }

        void exit_fault_handler_thread() {
            {
                const constexpr std::uint64_t one = 1;
                if (write(this->fault_handler_exit_fd, &one, sizeof(one)) == -1) {
                    osprey_fail_perror("write");
                }
            }
            this->fault_handler.join();
            close(this->fault_handler_exit_fd);
        }

        std::thread fault_handler;
        int fault_handler_exit_fd;
    };

    class SpeculativePageAllocator final : public PageAllocator {
    public:
        SpeculativePageAllocator(std::size_t aliased_segment_size_in_pages)
            : aliased_segment_size_in_bytes(aliased_segment_size_in_pages * page_size),
              next_segment_to_allocate(this->next_page_to_allocate) {
            this->create_anonymous_mapping();

            if (this->aliased_segment_size_in_bytes != 0) {
                this->aliased_segment_fd = memfd_create("osprey_aliased_page", 0);
                if (this->aliased_segment_fd == -1) {
                    osprey_fail_perror("memfd_create");
                }

                /*
                 * Has to be a shared-memory mapping for userfaultfd, yet a file-backed mapping
                 * for madvise(MADV_PAGEOUT). This is the remaining solution.
                 */
                // this->aliased_segment_fd = open("/dev/shm", O_TMPFILE | O_RDWR, S_IRUSR | S_IWUSR);
                // if (this->aliased_segment_fd == -1) {
                //     osprey_fail_perror("open(\".\", O_TMPFILE | O_RDWR, S_IRUSR | S_IWUSR)");
                // }

                int rv = ftruncate(this->aliased_segment_fd, this->aliased_segment_size_in_bytes);
                if (rv != 0) {
                    osprey_fail_perror("ftruncate");
                }
            } else {
                this->aliased_segment_fd = -1;

                if (this->watcher != nullptr) {
                    try {
                        this->watcher->watch_virtual_address_range(
                            reinterpret_cast<void*>(content_oblivious_memory_region_base),
                            content_oblivious_memory_region_size);
                    } catch (std::system_error& se) {
                        osprey_fail(se.what());
                    }
                }
            }

            this->spawn_fault_handler_thread();
        }

        virtual ~SpeculativePageAllocator() {
            this->exit_fault_handler_thread();

            this->unmap_region();

            if (this->aliased_segment_fd != -1 && close(this->aliased_segment_fd) != 0) {
                osprey_fail_perror("close");
            }
        }

        void* allocate_pages(std::size_t num_pages) override {
            void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);
            std::uintptr_t old_brk = this->next_segment_to_allocate;

            this->next_page_to_allocate += num_pages * page_size;

            if (this->aliased_segment_size_in_bytes != 0) {
                while (this->next_segment_to_allocate < this->next_page_to_allocate) {
                    void* result = mmap(reinterpret_cast<void*>(this->next_segment_to_allocate),
                                        this->aliased_segment_size_in_bytes, PROT_READ | PROT_WRITE,
                                        MAP_SHARED_VALIDATE | MAP_FIXED | MAP_NORESERVE, this->aliased_segment_fd, 0);
                    if (result == MAP_FAILED) {
                        osprey_fail_perror("allocate_aliased_page -> mmap");
                    }
                    assert(result == reinterpret_cast<void*>(this->next_segment_to_allocate));
                    this->next_segment_to_allocate += this->aliased_segment_size_in_bytes;
                }

                if (this->watcher != nullptr && this->next_segment_to_allocate > old_brk) {
                    try {
                        this->watcher->watch_virtual_address_range(reinterpret_cast<void*>(old_brk),
                                                                   this->next_segment_to_allocate - old_brk);
                    } catch (std::system_error& se) {
                        osprey_fail(se.what());
                    }
                }
            }

            return rv;
        }

    private:
        void fault_handler_thread() {
            const Environment& env = Environment::get();

            try {
                memprog::NoOpSinkHandler no_op_handler;
                memprog::OutputAccessHandler output_handler(memprog_fd, no_op_handler);
                std::unique_ptr<memprog::AccessHandler> tracer;
                switch (env.get_tracing_algorithm()) {
                case TracingAlgorithm::Unset:
                    return;
                case TracingAlgorithm::Microset:
                    tracer = std::make_unique<memprog::MicrosetTracer>(-1, env.get_window_size(), output_handler);
                    break;
                case TracingAlgorithm::FIFO:
                    tracer = std::make_unique<memprog::FIFOTracer>(-1, env.get_window_size(), output_handler);
                    break;
                case TracingAlgorithm::Unrecognized:
                default:
                    osprey_fail("unrecognized tracing algorithm");
                    break;
                }
                memprog::handle_page_faults(*this->watcher, this->fault_handler_exit_fd, *tracer);
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

        void spawn_fault_handler_thread() {
            this->fault_handler_exit_fd = eventfd(0, EFD_NONBLOCK);
            if (this->fault_handler_exit_fd == -1) {
                osprey_fail_perror("eventfd");
            }
            this->fault_handler = std::thread(&SpeculativePageAllocator::fault_handler_thread, this);
        }

        void exit_fault_handler_thread() {
            {
                const constexpr std::uint64_t one = 1;
                if (write(this->fault_handler_exit_fd, &one, sizeof(one)) == -1) {
                    osprey_fail_perror("write");
                }
            }
            this->fault_handler.join();
            close(this->fault_handler_exit_fd);
        }

        int aliased_segment_fd;
        std::size_t aliased_segment_size_in_bytes;
        std::uintptr_t next_segment_to_allocate;

        std::thread fault_handler;
        int fault_handler_exit_fd;
    };

    static std::unique_ptr<PageAllocator> create_page_allocator() {
        const Environment& env = Environment::get();
        if (env.is_speculative_mode()) {
            return std::make_unique<SpeculativePageAllocator>(env.get_aliased_segment_size());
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

    util::DisjointLatencyStreamStats ContentObliviousFaultWatcherPause::pause_stats("UFFD Pause", true);
    util::DisjointLatencyStreamStats ContentObliviousFaultWatcherPause::unpause_stats("UFFD Unpause", true);

    ContentObliviousFaultWatcherPause::ContentObliviousFaultWatcherPause(const struct iovec* iov, std::size_t count)
        : pause_iov(iov), pause_iov_count(count) {
        this->pause_watching();
    }

    ContentObliviousFaultWatcherPause::ContentObliviousFaultWatcherPause(std::uintptr_t all_pages_except)
        : pause_iov(&this->pause_iov_ranges[0]), pause_iov_count(2) {
        std::size_t total_bytes_allocated = page_allocator->get_total_bytes_allocated();

        if (page_offset(reinterpret_cast<void*>(all_pages_except)) != 0 ||
            all_pages_except < content_oblivious_memory_region_base ||
            all_pages_except - content_oblivious_memory_region_base >= total_bytes_allocated) {
            std::stringstream sstream;
            sstream << std::hex << all_pages_except;
            throw std::invalid_argument("Invalid page: 0x" + sstream.str());
        }

        this->pause_iov_ranges[0].iov_base = reinterpret_cast<void*>(content_oblivious_memory_region_base);
        this->pause_iov_ranges[0].iov_len = all_pages_except - content_oblivious_memory_region_base;
        this->pause_iov_ranges[1].iov_base = reinterpret_cast<void*>(all_pages_except + page_size);
        this->pause_iov_ranges[1].iov_len =
            total_bytes_allocated - (all_pages_except + page_size - content_oblivious_memory_region_base);

        if (this->pause_iov_ranges[0].iov_len == 0 || this->pause_iov_ranges[1].iov_len == 0) {
            this->pause_iov_count = 1;
            if (this->pause_iov_ranges[0].iov_len == 0) {
                this->pause_iov = &this->pause_iov_ranges[1];
            }
        }

        this->pause_watching();
    }

    ContentObliviousFaultWatcherPause::~ContentObliviousFaultWatcherPause() {
        this->unpause_watching();
    }

    void ContentObliviousFaultWatcherPause::pause_watching() {
        ContentObliviousFaultWatcherPause::pause_stats.start_event();
        // for (std::size_t i = 0; i != this->pause_iov_count; i++) {
        //     page_allocator->pause_watching_faults(reinterpret_cast<std::uintptr_t>(this->pause_iov[i].iov_base),
        //                                           this->pause_iov[i].iov_len);
        // }
        if (ioctl(page_allocator->get_fault_fd(), UFFDIO_PAUSE, nullptr) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_PAUSE)");
        }
        ContentObliviousFaultWatcherPause::pause_stats.finish_event();
    }

    void ContentObliviousFaultWatcherPause::unpause_watching() {
        ContentObliviousFaultWatcherPause::unpause_stats.start_event();
        // for (std::size_t i = 0; i != this->pause_iov_count; i++) {
        //     page_allocator->resume_watching_faults(reinterpret_cast<std::uintptr_t>(this->pause_iov[i].iov_base),
        //                                            this->pause_iov[i].iov_len);
        // }
        if (ioctl(page_allocator->get_fault_fd(), UFFDIO_UNPAUSE, nullptr) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNPAUSE)");
        }
        ContentObliviousFaultWatcherPause::unpause_stats.finish_event();
    }
}
