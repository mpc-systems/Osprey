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
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>

#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/circbuffer.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"

static constexpr const bool debug = false;

namespace osprey::memprog {
    MemoryProgrammer::MemoryProgrammer(pid_t target_pid, bool print_stats)
        : is_mapped_latencies("is_mapped", print_stats), clean_latencies("clean", print_stats),
          reclaim_latencies("reclaim", print_stats), prefetch_latencies("prefetch", print_stats),
          prefault_latencies("prefault", print_stats), waiting_latencies("waiting", print_stats), swapout_ready(false),
          swapout_stop(false), swapout_pages(), swapout_pages_pending() {
        if (target_pid <= 0) {
            this->pagemap_fd = open("/proc/self/pagemap", O_RDONLY);
            if (this->pagemap_fd == -1) {
                throw std::system_error(errno, std::generic_category(), "open(\"/proc/self/pagemap\", O_RDONLY)");
            }
            this->target_fd = -1;
        } else {
            this->target_fd = syscall(SYS_pidfd_open, target_pid, 0);
            if (this->target_fd == -1) {
                throw std::system_error(errno, std::generic_category(), "syscall(SYS_pidfd_open)");
            }

            std::stringstream ss;
            ss << "/proc/" << target_pid << "/pagemap";
            std::string pagemap_filepath = ss.str();

            this->pagemap_fd = open(pagemap_filepath.c_str(), O_RDONLY);
            if (this->pagemap_fd == -1) {
                close(this->target_fd);
                throw std::system_error(errno, std::generic_category(), "open(\"" + pagemap_filepath + "\", O_RDONLY)");
            }
        }
    }

    MemoryProgrammer::~MemoryProgrammer() {
        if (close(this->pagemap_fd) != 0) {
            lib::osprey_fail_perror("close(pagemap)");
        }
        if (this->target_fd != -1 && close(this->target_fd) != 0) {
            lib::osprey_fail_perror("close(pidfd)");
        }
    }

    bool MemoryProgrammer::is_mapped(std::uintptr_t address) {
        this->is_mapped_latencies.start_event();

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

        this->is_mapped_latencies.finish_event();

        /* Present bit is MSB. */
        return (pagemap_entry >> 63) != 0;
    }

    void MemoryProgrammer::clean_page(std::uintptr_t page_address, std::size_t page_size) {
        this->clean_latencies.start_event();

        if (this->target_fd == -1) {
            if (madvise(reinterpret_cast<void*>(page_address), page_size, MADV_PAGEOUT) != 0) {
                throw std::system_error(errno, std::generic_category(), "madvise(MADV_PAGEOUT)");
            }
        } else {
            struct iovec iov;
            iov.iov_base = reinterpret_cast<void*>(page_address);
            iov.iov_len = page_size;

            if (syscall(SYS_process_madvise, this->target_fd, &iov, static_cast<std::size_t>(1), MADV_PAGEOUT, 0) !=
                iov.iov_len) {
                throw std::system_error(errno, std::generic_category(), "syscall(SYS_process_madvise, MADV_PAGEOUT)");
            }
        }

        this->clean_latencies.finish_event();
    }

    void MemoryProgrammer::prefetch_pages(std::uintptr_t page_address, std::size_t num_pages) {
        struct iovec iov;
        iov.iov_base = reinterpret_cast<void*>(page_address);
        iov.iov_len = num_pages << lib::page_shift;

        this->prefetch_pages(&iov, 1);
    }

    void MemoryProgrammer::prefetch_pages(const struct iovec* iov, std::size_t count) {
        this->prefetch_latencies.start_event();

        if (this->target_fd == -1) {
            for (std::size_t i = 0; i != count; i++) {
                if (madvise(iov[i].iov_base, iov[i].iov_len, MADV_WILLNEED) != 0) {
                    throw std::system_error(errno, std::generic_category(), "madvise(MADV_WILLNEED)");
                }
            }
        } else {
            std::size_t total_bytes = 0;
            for (std::size_t i = 0; i != count; i++) {
                total_bytes += iov[i].iov_len;
            }
            if (syscall(SYS_process_madvise, this->target_fd, iov, count, MADV_WILLNEED, 0) != total_bytes) {
                throw std::system_error(errno, std::generic_category(), "syscall(SYS_process_madvise, MADV_WILLNEED)");
            }
        }

        this->prefetch_latencies.finish_event();
    }

    void MemoryProgrammer::prefault_pages(std::uintptr_t page_address, std::size_t num_pages) {
        struct iovec iov;
        iov.iov_base = reinterpret_cast<void*>(page_address);
        iov.iov_len = num_pages << lib::page_shift;

        this->prefault_pages(&iov, 1);
    }

    void MemoryProgrammer::prefault_pages(const struct iovec* iov, std::size_t count) {
        this->prefault_latencies.start_event();

        if (count != 0) {
            if (this->target_fd == -1) {
                for (std::size_t i = 0; i != count; i++) {
                    if (madvise(iov[i].iov_base, iov[i].iov_len, MADV_POPULATE_WRITE) != 0) {
                        throw std::system_error(errno, std::generic_category(), "madvise(MADV_POPULATE_WRITE)");
                    }
                }
            } else {
                std::size_t total_bytes = 0;
                for (std::size_t i = 0; i != count; i++) {
                    total_bytes += iov[i].iov_len;
                }
                if (syscall(SYS_process_madvise, this->target_fd, iov, count, MADV_POPULATE_WRITE, 0) != total_bytes) {
                    throw std::system_error(errno, std::generic_category(),
                                            "syscall(SYS_process_madvise, MADV_POPULATE_WRITE)");
                }
            }
        }

        this->prefault_latencies.finish_event();
    }

    void MemoryProgrammer::reclaim_pages(std::uintptr_t page_address, std::size_t page_size) {
        this->reclaim_latencies.start_event();
        if (madvise(reinterpret_cast<void*>(page_address), page_size, 24) != 0) {
            std::cerr << "Error in madvise(MADV_RECLAIM) for address 0x" << std::hex << page_address << std::dec << ": "
                      << std::strerror(errno) << std::endl;
            // throw std::system_error(errno, std::generic_category(), "madvise(MADV_RECLAIM)");
        }
        this->reclaim_latencies.finish_event();
    }

    void merge_pages(const std::set<std::uintptr_t>& pages, std::vector<struct iovec>& iovecs) {
        assert(iovecs.empty());
        if (pages.empty()) {
            return;
        }

        std::set<std::uintptr_t>::const_iterator pages_it = pages.begin();
        iovecs.push_back({reinterpret_cast<void*>(*(pages_it)), lib::page_size});
        ++pages_it;

        for (; pages_it != pages.end(); ++pages_it) {
            struct iovec& iov = iovecs.back();
            if (reinterpret_cast<std::uintptr_t>(iov.iov_base) + iov.iov_len == *pages_it) {
                iov.iov_len += lib::page_size;
            } else {
                iovecs.push_back({reinterpret_cast<void*>(*pages_it), lib::page_size});
            }
        }
    }

    std::size_t get_rss_kb() {
        std::ifstream stat_stream("/proc/self/stat", std::ios_base::in);

        // dummy vars for leading entries in stat that we don't care about
        std::string pid, comm, state, ppid, pgrp, session, tty_nr;
        std::string tpgid, flags, minflt, cminflt, majflt, cmajflt;
        std::string utime, stime, cutime, cstime, priority, nice;
        std::string zero, itrealvalue, starttime, vsize;

        std::size_t rss;

        stat_stream >> pid >> comm >> state >> ppid >> pgrp >> session >> tty_nr >> tpgid >> flags >> minflt >>
            cminflt >> majflt >> cmajflt >> utime >> stime >> cutime >> cstime >> priority >> nice >> zero >>
            itrealvalue >> starttime >> vsize >> rss; // don't care about the rest

        stat_stream.close();

        return rss * (sysconf(_SC_PAGE_SIZE) / 1024);
    }

    void MemoryProgrammer::async_swapout_pages() {
        while (!this->swapout_stop) {
            if (get_rss_kb() < 2097152 - 131072) {
                this->swapout_ready = false;
                continue;
            }
            if (this->swapout_ready) {
                std::vector<struct iovec> iovecs;
                merge_pages(this->swapout_pages, iovecs);
                for (struct iovec& iov : iovecs) {
                    this->clean_page(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
                    this->reclaim_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
                }
                this->swapout_ready = false;
            }
        }
    }

    BufferedProgrammer::BufferedProgrammer(pid_t target_pid, int input_trace_fd, std::size_t buffer_capacity,
                                           bool print_stats)
        : MemoryProgrammer(target_pid, print_stats), trace_fd(input_trace_fd), buffer(buffer_capacity), extra_bytes(0),
          trace_complete(false) {
    }

    bool BufferedProgrammer::buffer_trace() {
        struct iovec writable_space[2];
        std::size_t writable_count = this->buffer.start_write(writable_space);

        writable_space[0].iov_base = static_cast<std::uint8_t*>(writable_space[0].iov_base) + this->extra_bytes;
        writable_space[0].iov_len -= this->extra_bytes;

        ssize_t read_size = readv(trace_fd, writable_space, writable_count);
        if (read_size == 0) {
            this->trace_complete = true;
        } else if (read_size < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                goto exit;
            }
            throw std::system_error(errno, std::generic_category(), "readv");
        } else {
            std::size_t num_elem_read = read_size / sizeof(std::uintptr_t);
            std::size_t num_extra_bytes = read_size % sizeof(std::uintptr_t);

            this->extra_bytes += num_extra_bytes;
            num_elem_read += (this->extra_bytes / sizeof(std::uintptr_t));
            this->extra_bytes %= sizeof(std::uintptr_t);

            this->buffer.finish_write(num_elem_read);
        }

    exit:
        return this->trace_complete;
    }

    bool BufferedProgrammer::is_buffer_full() const {
        return this->buffer.get_space_unoccupied() == 0;
    }

    void program_memory_with_buffered_trace(PageFaultWatcher& watcher, BufferedProgrammer& programmer, int exit_fd) {
        struct pollfd poll_fds[3];

        poll_fds[0].fd = watcher.get_userfaultfd_fd();
        poll_fds[0].events = POLLIN;

        poll_fds[1].fd = programmer.get_trace_fd();
        poll_fds[1].events = POLLIN;

        poll_fds[2].fd = exit_fd;
        poll_fds[2].events = POLLIN;

        for (;;) {
            if (programmer.is_buffer_full()) {
                poll_fds[1].fd = -1;
            } else {
                poll_fds[1].fd = programmer.get_trace_fd();
            }

            int rv = poll(poll_fds, 3, -1);
            if (rv == -1) {
                throw std::system_error(errno, std::generic_category(), "poll");
            }

            if (poll_fds[0].revents != 0) {
                if (poll_fds[0].revents != POLLIN) {
                    std::cerr << "Unexpected poll flags on userfaultfd file descriptor: " << std::hex << "0x"
                              << poll_fds[0].revents << std::dec << std::endl;
                    return;
                }

                if (watcher.handle_pending_faults(programmer)) {
                    goto exit;
                }
            }

            if (poll_fds[1].revents != 0) {
                if ((poll_fds[1].revents & ~static_cast<short>(POLLIN | POLLHUP)) != 0) {
                    std::cerr << "Unexpected poll flags on trace file descriptor: " << std::hex << "0x"
                              << poll_fds[1].revents << std::dec << std::endl;
                    return;
                }

                programmer.buffer_trace();
            }

            if (poll_fds[2].revents != 0) {
                /* Exit signal */
                goto exit;
            }
        }

    exit:
        programmer.finish();
    }

    Buffered3POProgrammer::Buffered3POProgrammer(pid_t target_pid, int trace_fd, std::size_t num_lookahead_accesses,
                                                 std::size_t prefetch_batch_size, bool print_stats)
        : BufferedProgrammer(target_pid, trace_fd, num_lookahead_accesses + prefetch_batch_size, print_stats),
          lookahead(num_lookahead_accesses), batch_size(prefetch_batch_size), buffer_start_seq(0), next_prefetch_seq(0),
          key_page_seq(SIZE_MAX), key_page_address(UINTPTR_MAX), programming_complete(false),
          swapout_thread(&MemoryProgrammer::async_swapout_pages, this) {
    }

    Buffered3POProgrammer::~Buffered3POProgrammer() {
        std::cout << "[Buffered 3PO Programmer] Exiting: ";
        if (this->programming_complete) {
            std::cout << "synchronized until the end" << std::endl;
        } else {
            std::cout << "lost synchronization at sequence number " << this->key_page_seq << std::endl;
        }
        this->swapout_stop = true;
        this->swapout_thread.join();
    }

    void Buffered3POProgrammer::handle_access(const std::uintptr_t page_access) {
        if (this->key_page_seq == SIZE_MAX || page_access == this->key_page_address) {
            /* Buffer should start right after the current key page. */
            assert(this->key_page_seq + 1 == this->buffer_start_seq);

            std::set<std::uintptr_t> prefaulted;

            /*
             * Consider the current key page prefaulted; it will be faulted in when
             * resolving userfaultfd.
             */
            if (this->key_page_address != UINTPTR_MAX) {
                prefaulted.insert(this->key_page_address);
            }

            if constexpr (debug) {
                if (this->key_page_seq == SIZE_MAX) {
                    std::cout << "At first page fault" << std::endl;
                } else {
                    std::cout << "At key page: " << this->key_page_seq << std::endl;
                }
            }

            /* Prefetch the next batch. */
            std::size_t prefetch_end_seq = this->key_page_seq + this->lookahead + this->batch_size + 1;
            if constexpr (debug) {
                std::cout << "Prefetching: " << this->next_prefetch_seq << " (incl.) to " << prefetch_end_seq
                          << " (excl.)" << std::endl;
            }
            for (std::size_t prefetch_seq = this->next_prefetch_seq; prefetch_seq < prefetch_end_seq; prefetch_seq++) {
                std::size_t prefetch_idx = prefetch_seq - this->buffer_start_seq;

                /* Make sure that the item we'd like to prefetch is buffered. */
                while (prefetch_idx >= this->buffer.get_space_occupied()) {
                    if (this->buffer_trace()) {
                        this->programming_complete = true;
                        goto all_done;
                    }
                }

                /* Prefetch the page. */
                this->prefetch_vectorizer.add_range(reinterpret_cast<void*>(this->buffer[prefetch_idx]),
                                                    lib::page_size);
            }

            /* At this point, batch_size + lookahead pages are buffered. */

            /*
             * Prefault pages starting after our current key page, and ending at the earlier of
             * the following two points: (1) the place where we start looking for the next key page,
             * and (2) the place where we just prefetched above. Due to the second condition above,
             * if lookahead < batch_size, then not all pages are prefaulted!
             *
             * At some point, revisiting the second option may make sense. Just because we prefetched
             * a page, doesn't mean that prefaulting will block on I/O. The page may already be
             * present, or may not require I/O to prefault. Think about the very first batch; with
             * the above logic we won't prefault anything, even though these are zero-initialization
             * prefaults that would only help.
             *
             * If we enforce, as a policy, that lookahead >= batch_size, then we can remove the
             * second check. It will allow prefaulting on the very first batch, and have no other
             * effects --- a strict win. The only question is what to do when lookahead < batch_size.
             */
            {
                std::size_t prefault_end_seq =
                    std::min(this->buffer_start_seq + this->batch_size, this->next_prefetch_seq);
                if constexpr (debug) {
                    std::cout << "Prefaulting: " << this->buffer_start_seq << " (incl.) to " << prefault_end_seq
                              << " (excl.)" << std::endl;
                }
                /* Note that this->buffer_start_seq == this->key_page_seq + 1. */
                for (std::size_t prefault_seq = this->buffer_start_seq; prefault_seq != prefault_end_seq;
                     prefault_seq++) {
                    std::size_t prefault_idx = prefault_seq - this->buffer_start_seq;
                    std::uintptr_t prefault_address = this->buffer[prefault_idx];

                    if (!prefaulted.contains(prefault_address)) {
                        /* Prefault the page. */
                        this->prefault_vectorizer.add_range(reinterpret_cast<void*>(prefault_address), lib::page_size);
                        prefaulted.insert(prefault_address);
                    }
                }
            }

            this->next_prefetch_seq = prefetch_end_seq;

            /* Identify the next key page, starting at batch_size entries after the previous key page. */
            this->buffer.finish_read(this->batch_size);
            this->buffer_start_seq += this->batch_size;

            std::uintptr_t page_address;
            do {
                if constexpr (debug) {
                    std::cout << "Candidate key page: " << this->buffer_start_seq << std::endl;
                }

                /* Keep checking pages and see if any can be a key page. */
                while (this->buffer.get_space_occupied() == 0) {
                    if (this->buffer_trace()) {
                        this->programming_complete = true;
                        goto all_done;
                    }
                }

                page_address = *this->buffer.start_read_unchecked();
                this->buffer.finish_read();
                this->buffer_start_seq++;
            } while (prefaulted.contains(page_address));
            this->key_page_seq = this->buffer_start_seq - 1;
            this->key_page_address = page_address;

            this->clean_page(page_address, lib::page_size);

            /* Prefetch the key page, but don't prefault it. */
            this->prefetch_vectorizer.add_range(reinterpret_cast<void*>(page_address), lib::page_size);
            this->next_prefetch_seq = std::max(prefetch_end_seq, this->key_page_seq + 1);

            if constexpr (debug) {
                std::cout << "Key page: " << this->key_page_seq << " (" << std::hex << this->key_page_address
                          << std::dec << ")" << std::endl;
            }

            /* TODO: minimize sequence numbers to avoid overflow. */

        all_done:
            /* Actually prefetch and prefault. */
            {
                auto [iov, size] = this->prefetch_vectorizer.get_vector();
                this->prefetch_pages(iov, size);
                this->prefetch_vectorizer.clear();
            }
            {
                auto [iov, size] = this->prefault_vectorizer.get_vector();
                {
                    lib::ContentObliviousFaultWatcherPause pause(page_access);
                    this->prefault_pages(iov, size);
                }
                this->prefault_vectorizer.clear();
            }
            this->waiting_latencies.start_event();
            while (this->swapout_ready) {
            }
            this->waiting_latencies.finish_event();
            std::swap(this->swapout_pages, this->swapout_pages_pending);
            std::swap(this->swapout_pages_pending, prefaulted);
            this->swapout_ready = true;
        }
    }

    void Buffered3POProgrammer::finish() {
    }
}
