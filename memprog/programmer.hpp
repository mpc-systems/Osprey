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

#ifndef OSPREY_MEMPROG_PROGRAMMER_HPP_
#define OSPREY_MEMPROG_PROGRAMMER_HPP_

#include <sys/uio.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <iostream>
#include <set>
#include <thread>

#include "lib/page.hpp"
#include "memprog/circbuffer.hpp"
#include "memprog/handler.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"
#include "util/stats.hpp"

namespace osprey::memprog {
    class MemoryProgrammer : public AccessHandler {
    public:
        MemoryProgrammer(pid_t target_pid, bool print_stats = false);
        virtual ~MemoryProgrammer();

        void async_swapout_pages();

    protected:
        bool is_mapped(std::uintptr_t address);
        void clean_page(std::uintptr_t page_address, std::size_t page_size = lib::page_size);

        void prefetch_pages(std::uintptr_t page_address, std::size_t num_pages);
        void prefetch_pages(const struct iovec* iov, std::size_t count);
        void prefault_pages(std::uintptr_t page_address, std::size_t size);
        void prefault_pages(const struct iovec* iov, std::size_t count);
        void reclaim_pages(std::uintptr_t page_address, std::size_t page_size);

        util::AddressVectorizer prefetch_vectorizer;
        util::AddressVectorizer prefault_vectorizer;

        util::DisjointLatencyStreamStats waiting_latencies;

        std::set<std::uintptr_t> swapout_pages;
        std::set<std::uintptr_t> swapout_pages_pending;

        std::atomic<bool> swapout_stop;
        std::atomic<bool> swapout_ready;
        std::atomic<bool> swapout_prepare;

    private:
        int target_fd;
        int pagemap_fd;

        util::DisjointLatencyStreamStats is_mapped_latencies;
        util::DisjointLatencyStreamStats clean_latencies;
        util::DisjointLatencyStreamStats reclaim_latencies;
        util::DisjointLatencyStreamStats prefetch_latencies;
        util::DisjointLatencyStreamStats prefault_latencies;
    };

    class BufferedProgrammer : public MemoryProgrammer {
    public:
        BufferedProgrammer(pid_t target_pid, int input_trace_fd, std::size_t buffer_capacity, bool print_stats = false);

        bool buffer_trace();

        bool is_buffer_full() const;

        inline int get_trace_fd() const {
            return this->trace_fd;
        }

        CircularBuffer<std::uintptr_t>& get_buffer() {
            return this->buffer;
        }

    protected:
        CircularBuffer<std::uintptr_t> buffer;

    private:
        int trace_fd;

        std::size_t extra_bytes;
        bool trace_complete;
    };

    void program_memory_with_buffered_trace(PageFaultWatcher& watcher, BufferedProgrammer& programmer, int exit_fd);

    class Buffered3POProgrammer : public BufferedProgrammer {
    public:
        Buffered3POProgrammer(pid_t target_pid, int trace_fd, std::size_t num_lookahead_accesses,
                              std::size_t prefetch_batch_size, bool print_stats = false);
        virtual ~Buffered3POProgrammer();

        void handle_access(std::uintptr_t page_access) override;
        void finish() override;

    private:
        std::size_t lookahead;
        std::size_t batch_size;

        /* Index in the trace of the first entry in the buffer. */
        std::size_t buffer_start_seq;

        /* Index in the trace of the next entry to prefetch. */
        std::size_t next_prefetch_seq;

        /* Index in the trace of the current key page. */
        std::size_t key_page_seq;
        std::uintptr_t key_page_address;

        /* If true, done processing the entire trace. */
        bool programming_complete;

        std::thread swapout_thread;
    };
}

#endif
