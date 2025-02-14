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

#include <any>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <iostream>
#include <map>
#include <set>
#include <thread>

#include "lib/page.hpp"
#include "memprog/circbuffer.hpp"
#include "memprog/handler.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"
#include "util/fifoset.hpp"
#include "util/ringqueue.hpp"
#include "util/stats.hpp"

namespace osprey::memprog {
    enum ProgrammerState {
        NORMAL,
        CLEANING,
        CLEAR
    };

    class MemoryProgrammer : public AccessHandler {
    public:
        MemoryProgrammer(pid_t target_pid, bool print_stats = false);
        virtual ~MemoryProgrammer();

    protected:
        void get_mapped_page_set(std::set<util::PageAddress>& page_set) const;
        bool is_mapped(std::uintptr_t address);

        void prefetch_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);
        void prefault_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size, bool write = false);
        void reclaim_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);
        void clean_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);

        util::DisjointLatencyStreamStats is_mapped_latencies;
        util::DisjointLatencyStreamStats clean_latencies;
        util::DisjointLatencyStreamStats reclaim_latencies;
        util::DisjointLatencyStreamStats prefetch_latencies;
        util::DisjointLatencyStreamStats prefault_latencies;

        util::DisjointLatencyStreamStats madv_willneed_latencies;
        util::DisjointLatencyStreamStats madv_populate_latencies;
        util::DisjointLatencyStreamStats madv_pageout_latencies;
        util::DisjointLatencyStreamStats madv_reclaim_latencies;

        util::DisjointLatencyStreamStats update_page_set_latencies;

    private:
        int target_fd;
        int pagemap_fd;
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
    void merge_pages(const std::set<util::PageAddress>& pages, std::vector<struct iovec>& iovecs);
    void merge_pages_rw(const std::set<util::PageAddress>& pages, std::vector<std::pair<bool, struct iovec>>& iovecs);

    class Buffered3POProgrammer : public BufferedProgrammer {
    public:
        Buffered3POProgrammer(pid_t target_pid, int trace_fd, std::size_t mem_limit_low, std::size_t mem_limit_high,
                              std::size_t mem_limit_max, std::size_t prefetch_batch_size, bool print_stats = false);
        virtual ~Buffered3POProgrammer();

        void handle_access(util::PageAddress page_access) override;
        void finish() override;

    private:
        const std::size_t mem_limit_low;
        const std::size_t mem_limit_high;
        const std::size_t mem_limit_max;
        const std::size_t batch_size;

        util::PageAddress key_page_address;

        /* If true, done processing the entire trace. */
        bool programming_complete;

        util::FIFOSet<util::PageAddress> swapout_read_page_buffer;
        util::FIFOSet<util::PageAddress> swapout_write_page_buffer;

        util::RingQueue<std::pair<util::PageAddress, std::set<util::PageAddress>>> swapin_page_sets;
        util::RingQueue<std::pair<util::PageAddress, std::set<util::PageAddress>>> swapout_page_sets;

        inline std::pair<util::PageAddress, std::set<util::PageAddress>>& prefetch_page_set() {
            return this->swapin_page_sets[this->swapin_page_sets.capacity() - 1];
        }

        ProgrammerState programmer_state;
        std::size_t prev_rss_kb;
        std::size_t prev_rss_kb_swapout;

        inline std::pair<util::PageAddress, std::set<util::PageAddress>>& prefault_page_set() {
            return this->swapin_page_sets[1];
        }

        inline std::pair<util::PageAddress, std::set<util::PageAddress>>& clean_page_set() {
            return this->swapout_page_sets[this->swapout_page_sets.capacity() - 1];
        }

        inline std::pair<util::PageAddress, std::set<util::PageAddress>>& reclaim_page_set() {
            return this->swapout_page_sets[0];
        }

        inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& prefetch_page_set() const {
            return this->swapin_page_sets[this->swapin_page_sets.capacity() - 1];
        }

        inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& prefault_page_set() const {
            return this->swapin_page_sets[1];
        }

        inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& clean_page_set() const {
            return this->swapout_page_sets[this->swapout_page_sets.capacity() - 1];
        }

        inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& reclaim_page_set() const {
            return this->swapout_page_sets[0];
        }

        void handle_mem_overmax();
        bool check_future_key_page_address(util::PageAddress page_access);
        void exclude_future_accesses(std::set<util::PageAddress>& page_set);
        bool is_future_access(util::PageAddress page_address);
        bool is_uncleaned_page_address(util::PageAddress page_access) const;

        bool invalid_page_set(const std::pair<util::PageAddress, std::set<util::PageAddress>>& page_set) const;
        void invalidate_page_set(std::pair<util::PageAddress, std::set<util::PageAddress>>& page_set);

        void process_prefetch_page_set(std::map<std::string, std::any> args);
        void process_prefault_page_set(std::map<std::string, std::any> args);
        void process_clean_page_set(std::map<std::string, std::any> args);
        void process_reclaim_page_set(std::map<std::string, std::any> args);

        void set_programmer_state(std::size_t rss_kb);

        std::pair<util::PageAddress, std::set<util::PageAddress>> get_unmap_page_address();
        std::pair<util::PageAddress, std::set<util::PageAddress>> generate_page_set();
        void update_swapin_page_sets(std::map<std::string, std::any> args);
        std::size_t update_swapout_page_sets(std::map<std::string, std::any> args);
    };
}

#endif
