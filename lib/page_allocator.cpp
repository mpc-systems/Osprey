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
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <cassert>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <sstream>
#include <system_error>
#include <thread>

#include "lib/allocator.hpp"
#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "memprog/handler.hpp"
#include "memprog/programmer.hpp"
#include "memprog/tracer.hpp"
#include "memprog/watcher.hpp"
#include "page_allocator.hpp"
#include "pftracer/pftracerwrapper.hpp"
#include "util/address.hpp"
#include "util/spscqueue.hpp"

namespace osprey::lib {
    constexpr const char aliased_segment_path[] = "/dev/aliased";
    constexpr const int programmed_mode_core_id = 0;
    constexpr const int speculative_mode_core_id = 1;

    static void siguser1_handler(int signum);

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
                        this->watcher = nullptr;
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
            if (this->watcher == nullptr) {
                return -1;
            }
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
                if (this->watcher != nullptr) {
                    this->watcher->unwatch_virtual_address_range(reinterpret_cast<void*>(address), length);
                }
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

        void resume_watching_faults() {
            this->resume_watching_faults(content_oblivious_memory_region_base, this->get_total_bytes_allocated());
        }

        void resume_watching_faults(std::uintptr_t address, std::size_t length) {
            try {
                if (this->watcher != nullptr) {
                    this->watcher->watch_virtual_address_range(reinterpret_cast<void*>(address), length);
                }
            } catch (std::system_error& se) {
                osprey_fail(se.what());
            }
        }

        virtual bool is_paused() {
            return false;
        }

        virtual int get_program_tid() {
            return -1;
        }

        virtual void record_access(std::pair<std::uint64_t, util::PageAddress> page_address) {
            return;
        }

    protected:
        virtual void create_anonymous_mapping() = 0;

        void unmap_region() {
            int rv = munmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                            content_oblivious_memory_region_size);
            if (rv != 0) {
                osprey_fail_perror("munmap");
            }
        }

        void bind_to_core(int core_id) {
            // cpu_set_t cpuset;
            // CPU_ZERO(&cpuset);
            // CPU_SET(core_id, &cpuset);
            // if (sched_setaffinity(0, sizeof(cpuset), &cpuset) != 0) {
            //     osprey_fail_perror("sched_setaffinity");
            // }
            // return;
        }

        void* memory_region;
        std::uintptr_t next_page_to_allocate;
        std::unique_ptr<memprog::PageFaultWatcher> watcher;
    };

    class RegularPageAllocator final : public PageAllocator {
    public:
        RegularPageAllocator() {
            this->bind_to_core(programmed_mode_core_id);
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
        void create_anonymous_mapping() override {
            /*
             * Reserve the entire mapping up front. Guarantees that the
             * kernel won't use this part of the address space to satisfy
             * any other allocation.
             *
             * We need MAP_SHARED for userfaultfd to work.
             */
            this->memory_region = mmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                                       content_oblivious_memory_region_size, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
            if (this->memory_region == MAP_FAILED) {
                osprey_fail_perror("mmap");
            }

            assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);
        }

        void fault_handler_thread() {
            const Environment& env = Environment::get();

            assert(this->watcher != nullptr);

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
                    memprog::Buffered3POProgrammer buffered_3po_programmer(
                        -1, memprog_fd, env.get_mem_limit_low(), env.get_mem_limit_high(), env.get_mem_limit_max(),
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
        SpeculativePageAllocator() : paused(false), program_tid(gettid()) {
            signal(SIGUSR1, siguser1_handler);
            this->bind_to_core(speculative_mode_core_id);
            this->create_anonymous_mapping();
            this->spawn_fault_handler_thread();
        }

        virtual ~SpeculativePageAllocator() {
            std::cerr << "Remaining recorded accesses: " << this->recorded_accesses.size() << std::endl;
            this->exit_fault_handler_thread();

            this->unmap_region();

            if (this->aliased_segment_fd != -1 && close(this->aliased_segment_fd) != 0) {
                osprey_fail_perror("close");
            }
            std::cerr << "Remaining recorded accesses: " << this->recorded_accesses.size() << std::endl;
        }

        void* allocate_pages(std::size_t num_pages) override {
            void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

            this->next_page_to_allocate += num_pages * page_size;

            return rv;
        }

        bool is_paused() override {
            return this->paused;
        }

        int get_program_tid() override {
            return this->program_tid;
        }

        void record_access(std::pair<std::uint64_t, util::PageAddress> page_address) override {
            this->recorded_accesses.push(page_address);
        }

    private:
        void create_anonymous_mapping() override {
            /*
             * Reserve the entire mapping up front. Guarantees that the
             * kernel won't use this part of the address space to satisfy
             * any other allocation.
             *
             * We need MAP_SHARED for userfaultfd to work.
             */
            this->aliased_segment_fd = open(aliased_segment_path, O_RDWR);
            if (this->aliased_segment_fd == -1) {
                osprey_fail_perror("open");
            }
            this->memory_region =
                mmap(reinterpret_cast<void*>(content_oblivious_memory_region_base),
                     content_oblivious_memory_region_size + ignored_memory_region_size, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, this->aliased_segment_fd, 0);
            if (this->memory_region == MAP_FAILED) {
                osprey_fail_perror("mmap");
            }

            assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);
        }

        void fault_handler_thread() {
            const Environment& env = Environment::get();

            try {
                std::unique_ptr<memprog::AccessHandler> tracer;
                memprog::NoOpSinkHandler no_op_handler;
                memprog::OutputAccessHandler output_handler(memprog_fd, no_op_handler);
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
                collect_page_faults(std::move(tracer), env.get_window_size(), getpid(), this->fault_handler_exit_fd);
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

        void collect_page_faults(std::unique_ptr<memprog::AccessHandler> tracer, std::size_t window_size,
                                 int target_pid, int exit_fd) {
            struct pollfd poll_exit {
                .fd = exit_fd, .events = POLLIN,
            };
            std::size_t pf_counts = 0;

            osprey::pftracer::PFTracerWrapper pftracer(window_size, content_oblivious_memory_region_base,
                                                       content_oblivious_memory_region_size, target_pid);

            std::function<std::size_t(std::uint64_t)> handle_access_before = [this, &pftracer,
                                                                              &tracer](std::uint64_t timestamp) {
                std::size_t address_counts = 0;
                while (true) {
                    std::pair<std::uint64_t, util::PageAddress> ebpf_page_address =
                        (pftracer.queue_empty()) ? std::make_pair(std::numeric_limits<std::uint64_t>::max(),
                                                                  util::PageAddress::make_empty_page_address())
                                                 : pftracer.queue_front();
                    std::pair<std::uint64_t, util::PageAddress> user_page_address =
                        (this->recorded_accesses.size() == 0)
                            ? std::make_pair(std::numeric_limits<std::uint64_t>::max(),
                                             util::PageAddress::make_empty_page_address())
                            : this->recorded_accesses.front();

                    if (ebpf_page_address.first > timestamp && user_page_address.first > timestamp) {
                        break;
                    }

                    if (ebpf_page_address.first < user_page_address.first) {
                        tracer->handle_access(ebpf_page_address.second);
                        pftracer.queue_pop();
                    } else {
                        tracer->handle_access(user_page_address.second);
                        this->recorded_accesses.pop();
                    }

                    address_counts += 1;
                }
                return address_counts;
            };

            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                int rv = poll(&poll_exit, 1, 0);
                if (rv == -1) {
                    throw std::system_error(errno, std::generic_category(), "poll");
                }

                if (poll_exit.revents != 0) {
                    /* Exit signal */
                    goto exit;
                }

                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                std::uint64_t timestamp = ts.tv_sec * 1000000000 + ts.tv_nsec;

                pftracer.consume_rb();
                if (pftracer.queue_size() > window_size) {
                    std::cerr << "Queue size: " << pftracer.queue_size() << std::endl;
                    this->pause_program_thread();
                }

                pf_counts += handle_access_before(timestamp);

                this->unpause_program_thread();
            }

        exit:
            pf_counts += handle_access_before(std::numeric_limits<std::uint64_t>::max() - 1);

            std::cerr << "Total page faults: " << pf_counts << std::endl;
            tracer->finish();
        }

        void pause_program_thread() {
            this->paused = true;
            if (this->program_tid != -1) {
                kill(this->program_tid, SIGUSR1);
            }
        }

        void unpause_program_thread() {
            this->paused = false;
        }

        int aliased_segment_fd;
        int fault_handler_exit_fd;

        std::thread fault_handler;

        std::atomic<bool> paused;
        std::atomic<int> program_tid;

        util::SPSCQueue<std::pair<std::uint64_t, util::PageAddress>> recorded_accesses;
    };

    static std::unique_ptr<PageAllocator> create_page_allocator() {
        const Environment& env = Environment::get();
        if (env.is_speculative_mode()) {
            return std::make_unique<SpeculativePageAllocator>();
        } else if (env.is_programmed_mode()) {
            return std::make_unique<RegularPageAllocator>();
        }
        return nullptr;
    }

    static std::unique_ptr<PageAllocator> page_allocator = create_page_allocator();

    void* content_oblivious_page_allocate(std::size_t num_pages) {
        if (page_allocator == nullptr) {
            return mmap(nullptr, num_pages * page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        }
        return page_allocator->allocate_pages(num_pages);
    }

    void content_oblivious_page_drop(void* ptr, std::size_t num_pages) {
        if (page_allocator == nullptr) {
            munmap(ptr, num_pages * page_size);
            return;
        }
        page_allocator->drop_pages(ptr, num_pages);
    }

    void content_oblivious_address_range(struct iovec* iov) {
        if (page_allocator == nullptr) {
            iov->iov_base = nullptr;
            iov->iov_len = 0;
        }
        iov->iov_base = reinterpret_cast<void*>(content_oblivious_memory_region_base);
        iov->iov_len = page_allocator->get_total_bytes_allocated();
    }

    void content_oblivious_record_access(std::pair<std::uint64_t, util::PageAddress> page_address) {
        if (page_allocator == nullptr) {
            return;
        }

        if (static_cast<uintptr_t>(page_address.second) < lib::content_oblivious_memory_region_base ||
            static_cast<uintptr_t>(page_address.second) >
                lib::content_oblivious_memory_region_base + lib::content_oblivious_memory_region_size) {
            return;
        }
        page_allocator->record_access(page_address);
    }

    ContentObliviousFaultWatcherPause::ContentObliviousFaultWatcherPause() {
        this->pause_watching();
    }

    ContentObliviousFaultWatcherPause::~ContentObliviousFaultWatcherPause() {
        this->unpause_watching();
    }

    void ContentObliviousFaultWatcherPause::pause_watching() {
        if (page_allocator == nullptr) {
            return;
        }

        if (ioctl(page_allocator->get_fault_fd(), UFFDIO_PAUSE, nullptr) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_PAUSE)");
        }
    }

    void ContentObliviousFaultWatcherPause::unpause_watching() {
        if (page_allocator == nullptr) {
            return;
        }

        if (ioctl(page_allocator->get_fault_fd(), UFFDIO_UNPAUSE, nullptr) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNPAUSE)");
        }
    }

    static void siguser1_handler(int signum) {
        if (page_allocator == nullptr) {
            return;
        }

        // std::cerr << "Received SIGUSR1 from " << gettid() << " pause status: " << page_allocator->is_paused()
        //           << " program_tid: " << page_allocator->get_program_tid() << std::endl;
        if (signum == SIGUSR1) {
            if (gettid() == page_allocator->get_program_tid()) {
                while (page_allocator->is_paused()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }
        // std::cerr << "Resumed from SIGUSR1" << std::endl;
    }
}
