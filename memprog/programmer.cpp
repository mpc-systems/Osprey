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
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <regex>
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
    std::vector<std::pair<struct iovec, std::size_t>> get_oblivious_rss_sections_kb(bool force_update);

    MemoryProgrammer::MemoryProgrammer(pid_t target_pid, bool print_stats)
        : is_mapped_latencies("is_mapped", print_stats), clean_latencies("clean", print_stats),
          reclaim_latencies("reclaim", print_stats), prefetch_latencies("prefetch", print_stats),
          prefault_latencies("prefault", print_stats), madv_willneed_latencies("madv_willneed", print_stats),
          madv_populate_latencies("madv_populate", print_stats), madv_pageout_latencies("madv_pageout", print_stats),
          madv_reclaim_latencies("madv_reclaim", print_stats),
          update_page_set_latencies("update_page_set", print_stats) {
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

    void MemoryProgrammer::get_mapped_page_set(std::set<util::PageAddress>& page_set) const {
        std::vector<std::pair<struct iovec, std::size_t>> rss_sections_kb = get_oblivious_rss_sections_kb(true);

        /*
         * https://www.kernel.org/doc/Documentation/vm/pagemap.txt says,
         * "Reading from any of the files will return -EINVAL if you are not
         * starting the read on an 8-byte boundary (e.g., if you sought an odd
         * number of bytes into the file), or if the size of the read is not a
         * multiple of 8 bytes." Based on this, it seems that there won't be
         * any short reads for a read of 8 bytes, as there would be no way to
         * recover from one.
         */
        for (const std::pair<struct iovec, std::size_t>& rss_section_kb : rss_sections_kb) {
            std::size_t page_num = rss_section_kb.second >> 2;
            std::size_t offset = lib::page_number(rss_section_kb.first.iov_base) * sizeof(std::uint64_t);
            std::uint64_t* pagemap_entry = new std::uint64_t[page_num];
            ssize_t rv = pread64(this->pagemap_fd, reinterpret_cast<void*>(pagemap_entry),
                                 sizeof(std::uint64_t) * page_num, offset);
            if (rv != sizeof(std::uint64_t) * page_num) {
                std::cerr << "Return value from pread64(pagemap) " << rv << " did not match expected size "
                          << sizeof(std::uint64_t) * page_num << std::endl;
                std::cerr << "Bad address in get_mapped_page_address at 0x" << std::hex
                          << reinterpret_cast<std::uintptr_t>(rss_section_kb.first.iov_base) << std::dec << std::endl;
                return;
                // throw std::system_error(errno, std::generic_category(), "pread64(pagemap)");
            }

            for (std::size_t i = 0; i < page_num; i++) {
                if ((pagemap_entry[i] >> 63) != 0) {
                    page_set.insert(util::PageAddress(reinterpret_cast<std::uintptr_t>(rss_section_kb.first.iov_base) +
                                                      (i << lib::page_shift)));
                }
            }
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
            std::cerr << "Bad address 0x" << std::hex << address << std::dec << std::endl;
            return false;
            // throw std::system_error(errno, std::generic_category(), "pread64(pagemap)");
        }

        this->is_mapped_latencies.finish_event();

        /* Present bit is MSB. */
        return (pagemap_entry >> 63) != 0;
    }

    void MemoryProgrammer::clean_pages(std::uintptr_t page_address, std::size_t page_size) {
        // std::cerr << "Cleaning from 0x" << std::hex << page_address << " to 0x" << page_address + page_size <<
        // std::dec
        //           << std::endl;
        this->madv_pageout_latencies.start_event();
        if (madvise(reinterpret_cast<void*>(page_address), page_size, MADV_PAGEOUT) != 0) {
            throw std::system_error(errno, std::generic_category(), "madvise(MADV_PAGEOUT)");
        }
        this->madv_pageout_latencies.finish_event();
        // std::cerr << "= Cleaning from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << std::endl;
    }

    void MemoryProgrammer::prefetch_pages(std::uintptr_t page_address, std::size_t page_size) {
        // std::cerr << "Prefetching from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << std::endl;
        this->madv_willneed_latencies.start_event();
        if (madvise(reinterpret_cast<void*>(page_address), page_size, MADV_WILLNEED) != 0) {
            throw std::system_error(errno, std::generic_category(), "madvise(MADV_WILLNEED)");
        }
        this->madv_willneed_latencies.finish_event();
        // std::cerr << "= Prefetching from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << std::endl;
    }

    void MemoryProgrammer::prefault_pages(std::uintptr_t page_address, std::size_t page_size, bool write) {
        // std::cerr << "Prefaulting from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << " as write " << write << std::endl;
        this->madv_populate_latencies.start_event();
        if (madvise(reinterpret_cast<void*>(page_address), page_size,
                    (write) ? MADV_POPULATE_WRITE : MADV_POPULATE_READ) != 0) {
            throw std::system_error(errno, std::generic_category(), "madvise(MADV_POPULATE)");
        }
        this->madv_populate_latencies.finish_event();
        // std::cerr << "= Prefaulting from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << " as write " << write << std::endl;
    }

    void MemoryProgrammer::reclaim_pages(std::uintptr_t page_address, std::size_t page_size) {
        // std::cerr << "Reclaiming from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << std::endl;
        this->madv_reclaim_latencies.start_event();
        if (madvise(reinterpret_cast<void*>(page_address), page_size, 24) != 0) {
            throw std::system_error(errno, std::generic_category(), "madvise(MADV_RECLAIM)");
        }
        this->madv_reclaim_latencies.finish_event();
        // std::cerr << "= Reclaiming from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
        //           << std::dec << std::endl;
    }

    void merge_pages(const std::set<util::PageAddress>& pages, std::vector<struct iovec>& iovecs) {
        assert(iovecs.empty());
        if (pages.empty()) {
            return;
        }

        std::set<util::PageAddress>::const_iterator pages_it = pages.begin();
        iovecs.push_back({reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size});
        ++pages_it;

        for (; pages_it != pages.end(); ++pages_it) {
            struct iovec& iov = iovecs.back();
            if (reinterpret_cast<std::uintptr_t>(iov.iov_base) + iov.iov_len ==
                static_cast<std::uintptr_t>(*pages_it)) {
                iov.iov_len += lib::page_size;
            } else {
                iovecs.push_back({reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size});
            }
        }
    }

    void merge_pages_rw(const std::set<util::PageAddress>& pages, std::vector<std::pair<bool, struct iovec>>& iovecs) {
        assert(iovecs.empty());
        if (pages.empty()) {
            return;
        }

        std::set<util::PageAddress>::const_iterator pages_it = pages.begin();
        iovecs.push_back({pages_it->is_write_page_address(),
                          {reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size}});
        ++pages_it;

        for (; pages_it != pages.end(); ++pages_it) {
            std::pair<bool, struct iovec>& iov = iovecs.back();
            if (reinterpret_cast<std::uintptr_t>(iov.second.iov_base) + iov.second.iov_len ==
                    static_cast<std::uintptr_t>(*pages_it) &&
                iov.first == pages_it->is_write_page_address()) {
                iov.second.iov_len += lib::page_size;
            } else {
                iovecs.push_back({pages_it->is_write_page_address(),
                                  {reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size}});
            }
        }
    }

    std::pair<std::chrono::steady_clock::time_point, std::size_t> rss_kb_cache = {
        std::chrono::steady_clock::time_point(), 0};
    std::size_t get_rss_kb(bool force_update) {
        if (!force_update &&
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - rss_kb_cache.first)
                    .count() < 1000) {
            return rss_kb_cache.second;
        }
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

        rss_kb_cache = {std::chrono::steady_clock::now(), rss * (sysconf(_SC_PAGE_SIZE) / 1024)};
        return rss_kb_cache.second;
    }

    std::size_t getline_after(std::ifstream& stream, std::string& line, std::size_t num_lines) {
        std::size_t i;
        for (i = 0; i < num_lines; i++) {
            if (!std::getline(stream, line)) {
                break;
            }
        }
        return i;
    }

    static std::pair<std::chrono::steady_clock::time_point, std::vector<std::pair<struct iovec, std::size_t>>>
        oblivious_rss_kb_cache = {std::chrono::steady_clock::time_point(),
                                  std::vector<std::pair<struct iovec, std::size_t>>()};
    std::vector<std::pair<struct iovec, std::size_t>> get_oblivious_rss_sections_kb(bool force_update) {
        std::chrono::steady_clock::time_point timestamp = std::chrono::steady_clock::now();
        if (!force_update &&
            std::chrono::duration_cast<std::chrono::milliseconds>(timestamp - oblivious_rss_kb_cache.first).count() <
                1000) {
            return oblivious_rss_kb_cache.second;
        }

        std::string line;
        std::ifstream smaps_stream("/proc/self/smaps", std::ios_base::in);
        std::size_t line_count = 0;
        std::regex smaps_entry_range_regex("([0-9a-f]+)-([0-9a-f]+) .*");
        std::vector<std::pair<struct iovec, std::size_t>> oblivious_rss_sections_kb;

        while (std::getline(smaps_stream, line)) {
            if (line_count % 23 == 0) {
                if (line.starts_with("620000")) {
                    std::uintptr_t smaps_entry_start_address, smaps_entry_end_address;
                    std::smatch smaps_entry_range_match;
                    if (std::regex_match(line, smaps_entry_range_match, smaps_entry_range_regex)) {
                        std::istringstream iss_address(smaps_entry_range_match[1].str() + " " +
                                                       smaps_entry_range_match[2].str());
                        iss_address >> std::hex >> smaps_entry_start_address >> smaps_entry_end_address >> std::dec;
                        line_count += getline_after(smaps_stream, line, 4);
                        std::istringstream iss_rss(line);
                        std::string smaps_entry_name, smaps_entry_unit;
                        std::size_t smaps_entry_size;
                        iss_rss >> smaps_entry_name >> smaps_entry_size >> smaps_entry_unit;
                        oblivious_rss_sections_kb.push_back({{reinterpret_cast<void*>(smaps_entry_start_address),
                                                              smaps_entry_end_address - smaps_entry_start_address},
                                                             smaps_entry_size});
                    }
                } else if (oblivious_rss_sections_kb.size() > 0) {
                    break;
                }
            }
            line_count++;
        }

        oblivious_rss_kb_cache = {timestamp, oblivious_rss_sections_kb};
        return oblivious_rss_sections_kb;
    }

    std::size_t get_oblivious_rss_kb(bool force_update) {
        std::vector<std::pair<struct iovec, std::size_t>> oblivious_rss_sections_kb =
            get_oblivious_rss_sections_kb(force_update);
        std::size_t oblivious_rss_kb = 0;
        for (const std::pair<struct iovec, std::size_t>& entry : oblivious_rss_sections_kb) {
            oblivious_rss_kb += entry.second;
        }
        return oblivious_rss_kb;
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

    Buffered3POProgrammer::Buffered3POProgrammer(pid_t target_pid, int trace_fd, std::size_t mem_limit_low,
                                                 std::size_t mem_limit_high, std::size_t mem_limit_max,
                                                 std::size_t prefetch_batch_size, bool print_stats)
        : BufferedProgrammer(target_pid, trace_fd, prefetch_batch_size * 4, print_stats), mem_limit_low(mem_limit_low),
          mem_limit_high(mem_limit_high), mem_limit_max(mem_limit_max), batch_size(prefetch_batch_size),
          key_page_address(util::PageAddress::make_initial_page_address()), programming_complete(false),
          reclaim_page_set_index(0), clean_page_set_index(7), prefault_page_set_index(11), prefetch_page_set_index(15),
          operate_page_sets(16, {util::PageAddress::make_initial_page_address(), {}}),
          operating_page_set_size((lib::page_size >> 10) * this->batch_size * this->operate_page_sets.capacity()) {
    }

    Buffered3POProgrammer::~Buffered3POProgrammer() {
        std::cout << "[Buffered 3PO Programmer] Exiting: ";
        if (this->programming_complete) {
            std::cout << "synchronized until the end" << std::endl;
        } else {
            std::cout << "lost synchronization" << std::endl;
        }
    }

    bool Buffered3POProgrammer::check_future_key_page_address(util::PageAddress page_access) {
        bool is_future_key_page_address = false;
        for (std::size_t i = this->prefault_page_set_index + 1; i < this->operate_page_sets.capacity(); i++) {
            if (this->operate_page_sets[i].first == page_access) {
                this->operate_page_sets[i].first.mark_invalid_page_address();
                this->operate_page_sets[i].first.mark_skipped_page_address();
                is_future_key_page_address = true;
            }
        }
        return is_future_key_page_address;
    }

    void Buffered3POProgrammer::exclude_future_accesses(std::set<util::PageAddress>& page_set,
                                                        std::size_t future_page_set_start_index,
                                                        std::size_t future_page_set_end_index) {
        std::set<util::PageAddress> tmp_page_set;
        for (std::size_t i = future_page_set_start_index; i < future_page_set_end_index; i++) {
            std::set_difference(page_set.begin(), page_set.end(), this->operate_page_sets[i].second.begin(),
                                this->operate_page_sets[i].second.end(),
                                std::inserter(tmp_page_set, tmp_page_set.begin()));
            page_set = std::move(tmp_page_set);
        }
    }

    std::size_t Buffered3POProgrammer::is_prefaulted_uncleaned_page_address(util::PageAddress page_access,
                                                                            std::size_t page_set_index) const {
        std::size_t prefaulted_uncleaned_page_set_num = this->prefault_page_set_index - this->clean_page_set_index;
        if (page_set_index < prefaulted_uncleaned_page_set_num || page_set_index > this->operate_page_sets.capacity()) {
            return std::numeric_limits<std::size_t>::max();
        }
        for (std::size_t i = page_set_index - prefaulted_uncleaned_page_set_num; i < page_set_index; i++) {
            if (this->operate_page_sets[i].second.find(page_access) != this->operate_page_sets[i].second.end()) {
                return i;
            }
        }
        return std::numeric_limits<std::size_t>::max();
    }

    std::size_t Buffered3POProgrammer::handle_mem_overmax() {
        this->clean_pages(lib::content_oblivious_memory_region_base, lib::content_oblivious_memory_region_size);
        this->reclaim_pages(lib::content_oblivious_memory_region_base, lib::content_oblivious_memory_region_size);
        return 0;
    }

    std::pair<util::PageAddress, std::set<util::PageAddress>> Buffered3POProgrammer::get_unmap_page_address() {
        std::set<util::PageAddress> mapped_page_set;
        util::PageAddress page_address = util::PageAddress::make_invalid_page_address();

        do {
            while (this->buffer.get_space_occupied() == 0) {
                if (this->buffer_trace()) {
                    this->programming_complete = true;
                    page_address.mark_invalid_page_address();
                    page_address.mark_exiting_page_address();
                    goto out;
                }
            }
            page_address = *this->buffer.start_read_unchecked();
            this->buffer.finish_read();
            if (static_cast<std::uintptr_t>(page_address) == 0) {
                page_address.mark_invalid_page_address();
                continue;
            }
            if (this->is_prefaulted_uncleaned_page_address(page_address, this->operate_page_sets.capacity()) !=
                std::numeric_limits<std::size_t>::max()) {
                page_address.mark_invalid_page_address();
                continue;
            }

            mapped_page_set.insert(page_address);
            if (page_address == this->key_page_address) {
                page_address.mark_invalid_page_address();
                continue;
            }

            this->clean_pages(page_address, lib::page_size);
        } while (page_address.is_invalid_page_address() || this->is_mapped(page_address));

    out:
        mapped_page_set.erase(page_address);
        return {page_address, mapped_page_set};
    }

    std::pair<util::PageAddress, std::set<util::PageAddress>> Buffered3POProgrammer::generate_page_set() {
        std::set<util::PageAddress> page_set;
        util::PageAddress page_address = util::PageAddress::make_invalid_page_address();
        for (std::size_t i = 0; i < this->batch_size; i++) {
            while (this->buffer.get_space_occupied() == 0) {
                if (this->buffer_trace()) {
                    this->programming_complete = true;
                    page_address.mark_invalid_page_address();
                    goto out;
                }
            }

            page_address = *this->buffer.start_read_unchecked();
            this->buffer.finish_read();
            if (static_cast<std::uintptr_t>(page_address) == 0) {
                page_address.mark_invalid_page_address();
                continue;
            }
            page_set.insert(page_address);
        }
    out:
        std::pair<util::PageAddress, std::set<util::PageAddress>> unmap_page_address = this->get_unmap_page_address();
        page_set.insert(unmap_page_address.second.begin(), unmap_page_address.second.end());
        unmap_page_address.first.mark_updated_page_address();
        return {unmap_page_address.first, page_set};
    }

    std::size_t Buffered3POProgrammer::update_operate_page_sets(util::PageAddress page_access) {
        std::size_t num_batches = 0;
        while (true) {
            this->operate_page_sets.push(std::move(this->generate_page_set()));
            num_batches += 1;

            if (this->prefault_page_set().first == page_access) {
                this->prefault_page_set().first.mark_invalid_page_address();
                this->prefault_page_set().first.mark_skipped_page_address();
            }

            if (this->prefault_page_set().first.is_invalid_page_address()) {
                if (this->prefault_page_set().first.is_exiting_page_address()) {
                    break;
                } else if (this->prefault_page_set().first.is_initial_page_address() ||
                           this->prefault_page_set().first.is_skipped_page_address()) {
                    continue;
                }
            }

            this->clean_pages(static_cast<std::uintptr_t>(this->prefault_page_set().first), lib::page_size);
            if (this->is_mapped(this->prefault_page_set().first)) {
                this->prefault_page_set().first.mark_invalid_page_address();
                this->prefault_page_set().first.mark_skipped_page_address();
                continue;
            }

            break;
        }

        this->key_page_address = this->prefault_page_set().first;

        return num_batches;
    }

    void Buffered3POProgrammer::process_prefetch_page_set(std::map<std::string, std::any> args) {
        std::size_t num_batches = any_cast<std::size_t>(args.at("num_batches"));
        std::size_t prefetch_start_index =
            (this->prefetch_page_set_index > num_batches) ? this->prefetch_page_set_index - num_batches : 0;
        for (std::size_t i = prefetch_start_index; i < this->prefetch_page_set_index; i++) {
            std::vector<struct iovec> iovecs;
            merge_pages(this->operate_page_sets[i].second, iovecs);
            for (struct iovec& iov : iovecs) {
                this->prefetch_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
            }
            if (!this->operate_page_sets[i].first.is_invalid_page_address()) {
                this->prefetch_pages(static_cast<std::uintptr_t>(this->operate_page_sets[i].first), lib::page_size);
            }
            this->operate_page_sets[i].first.mark_prefetched_page_address();
        }
    }

    void Buffered3POProgrammer::process_prefault_page_set(std::map<std::string, std::any> args) {
        std::size_t num_batches = any_cast<std::size_t>(args.at("num_batches"));
        if (num_batches == 0) {
            return;
        }
        num_batches -= 1;
        util::PageAddress page_access = any_cast<util::PageAddress>(args.at("page_access"));
        std::size_t prefault_start_index =
            (this->prefault_page_set_index > num_batches) ? this->prefault_page_set_index - num_batches : 0;
        for (std::size_t i = prefault_start_index; i <= this->prefault_page_set_index; i++) {
            std::vector<std::pair<bool, struct iovec>> iovecs;
            std::set<util::PageAddress> page_set = this->operate_page_sets[i].second;
            page_set.erase(page_access);
            page_set.erase(this->operate_page_sets[i].first);
            merge_pages_rw(page_set, iovecs);
            {
                lib::ContentObliviousFaultWatcherPause pause;
                for (std::pair<bool, struct iovec>& iov : iovecs) {
                    this->prefault_pages(reinterpret_cast<std::uintptr_t>(iov.second.iov_base), iov.second.iov_len,
                                         iov.first);
                }
            }
        }
    }

    void Buffered3POProgrammer::process_clean_page_set(std::map<std::string, std::any> args) {
        std::size_t rss_kb = any_cast<std::size_t>(args.at("rss_kb"));
        if (rss_kb < std::max(this->operating_page_set_size, this->mem_limit_low)) {
            return;
        }
        std::size_t num_batches = any_cast<std::size_t>(args.at("num_batches"));
        if (num_batches == 0) {
            return;
        }
        num_batches -= 1;
        std::size_t clean_start_index =
            (this->clean_page_set_index > num_batches) ? this->clean_page_set_index - num_batches : 0;
        std::size_t prefault_start_index =
            (this->prefault_page_set_index > num_batches) ? this->prefault_page_set_index - num_batches : 0;
        for (std::size_t i = clean_start_index; i <= this->clean_page_set_index; i++) {
            std::vector<std::pair<bool, struct iovec>> iovecs;
            std::set<util::PageAddress> page_set = this->operate_page_sets[i].second;
            this->exclude_future_accesses(page_set, prefault_start_index, this->operate_page_sets.capacity());
            if (page_set.empty()) {
                continue;
            }
            merge_pages_rw(page_set, iovecs);
            for (std::pair<bool, struct iovec>& iov : iovecs) {
                if (iov.first && rss_kb < std::max(this->operating_page_set_size, this->mem_limit_high)) {
                    continue;
                }
                this->clean_pages(reinterpret_cast<std::uintptr_t>(iov.second.iov_base), iov.second.iov_len);
            }
            this->operate_page_sets[i].first.mark_cleaned_page_address();
        }
        return;
    }

    void Buffered3POProgrammer::process_reclaim_page_set(std::map<std::string, std::any> args) {
        std::size_t num_batches = any_cast<std::size_t>(args.at("num_batches"));
        if (num_batches == 0) {
            return;
        }
        num_batches -= 1;
        std::size_t reclaim_start_index =
            (this->reclaim_page_set_index > num_batches) ? this->reclaim_page_set_index - num_batches : 0;
        for (std::size_t i = reclaim_start_index; i <= this->reclaim_page_set_index; i++) {
            if (!this->operate_page_sets[i].first.is_cleaned_page_address()) {
                continue;
            }
            std::vector<struct iovec> iovecs;
            merge_pages(this->operate_page_sets[i].second, iovecs);
            for (struct iovec& iov : iovecs) {
                this->reclaim_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
            }
        }
        return;
    }

    std::size_t Buffered3POProgrammer::consume_num_batches_updated() {
        for (std::size_t i = this->operate_page_sets.capacity() - 1; i >= 0; i--) {
            bool is_updated = this->operate_page_sets[i].first.is_updated_page_address();
            this->operate_page_sets[i].first.unmark_updated_page_address();
            if (!is_updated) {
                return this->operate_page_sets.capacity() - i - 1;
            }
        }
        return this->operate_page_sets.capacity();
    }

    void Buffered3POProgrammer::handle_sync_access(util::PageAddress page_access) {
        // std::cerr << "handling access to page 0x" << std::hex << page_access << " with key page 0x"
        //           << this->key_page_address << std::dec << " write " << page_access.is_write_page_address() <<
        //           std::endl;

        this->check_future_key_page_address(page_access);

        std::size_t rss_kb;

        if ((rss_kb = get_rss_kb(false)) > this->mem_limit_max) {
            do {
                std::cerr << "rss_kb " << rss_kb << " is greater than mem_limit_max " << this->mem_limit_low
                          << std::endl;
                if (!this->handle_mem_overmax()) {
                    break;
                }
            } while ((rss_kb = get_rss_kb(true)) > this->mem_limit_low);
        }

        if (this->key_page_address.is_initial_page_address() || this->key_page_address == page_access) {
            this->update_page_set_latencies.start_event();
            std::size_t num_batches = this->update_operate_page_sets(page_access);
            this->update_page_set_latencies.finish_event();

            this->prefetch_latencies.start_event();
            this->process_prefetch_page_set({{"num_batches", num_batches}, {"rss_kb", rss_kb}});
            this->prefetch_latencies.finish_event();

            this->prefault_latencies.start_event();
            this->process_prefault_page_set({{"page_access", page_access}, {"num_batches", num_batches}});
            this->prefault_latencies.finish_event();
        } else {
            // std::cerr << "key page address 0x" << std::hex << this->key_page_address << " does not match page access
            // 0x"
            //           << page_access << std::dec << std::endl;
        }
    }

    void Buffered3POProgrammer::handle_async_access(util::PageAddress page_access) {
        if (!this->key_page_address.is_consumed_page_address()) {
            this->key_page_address.mark_consumed_page_address();

            std::size_t num_batches = this->consume_num_batches_updated();
            std::size_t rss_kb = get_rss_kb(false);

            this->clean_latencies.start_event();
            this->process_clean_page_set({{"num_batches", num_batches}, {"rss_kb", rss_kb}});
            this->clean_latencies.finish_event();

            this->reclaim_latencies.start_event();
            this->process_reclaim_page_set({{"num_batches", num_batches}});
            this->reclaim_latencies.finish_event();
        }
    }

    void Buffered3POProgrammer::handle_access(util::PageAddress page_access) {
        if (page_access.is_asyncop_page_address()) {
            this->handle_async_access(page_access);
        } else {
            this->handle_sync_access(page_access);
        }
    }

    void Buffered3POProgrammer::finish() {
    }
}
