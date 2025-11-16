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
#include "memprog/circbuffer.hpp"
#include "memprog/threadhook.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"

static constexpr const bool debug = false;

namespace osprey::memprog {
	std::vector<std::pair<struct iovec, std::size_t>> get_oblivious_rss_sections_kb(bool force_update);

	MemoryProgrammer::MemoryProgrammer(pid_t target_pid)
		: clean_latencies("clean", true), reclaim_latencies("reclaim", true), prefetch_latencies("prefetch", true),
		  prefault_latencies("prefault", true), madv_willneed_latencies("madv_willneed", true),
		  madv_populate_latencies("madv_populate", true), madv_pageout_latencies("madv_pageout", true),
		  madv_reclaim_latencies("madv_reclaim", true), update_swapin_page_set_latencies("update_swapin_page_set", true),
		  update_swapout_page_set_latencies("update_swapout_page_set", true),
		  generate_page_set_latencies("generate_page_set", true), pkey_mprotect_latencies("pkey_mprotect", true) {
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

	void MemoryProgrammer::clean_pages(std::uintptr_t page_address, std::size_t page_size) {
		// std::cerr << "Cleaning from 0x" << std::hex << page_address << " to 0x" << page_address + page_size <<
		// std::dec
		// 		  << std::endl;
		this->madv_pageout_latencies.start_event();

		if (page_address == 0) {
			return;
		}

		if (madvise(reinterpret_cast<void*>(page_address), page_size, MADV_PAGEOUT) != 0) {
			throw std::system_error(errno, std::generic_category(), "madvise(MADV_PAGEOUT)");
		}
		this->madv_pageout_latencies.finish_event();
		// std::cerr << "= Cleaning from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		//           << std::dec << std::endl;
	}

	void MemoryProgrammer::prefetch_pages(std::uintptr_t page_address, std::size_t page_size) {
		// std::cerr << "Prefetching from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		// 		  << std::dec << std::endl;
		this->madv_willneed_latencies.start_event();

		if (page_address == 0) {
			return;
		}

		if (madvise(reinterpret_cast<void*>(page_address), page_size, MADV_WILLNEED) != 0) {
			throw std::system_error(errno, std::generic_category(), "madvise(MADV_WILLNEED)");
		}
		this->madv_willneed_latencies.finish_event();
		// std::cerr << "= Prefetching from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		//           << std::dec << std::endl;
	}

	void MemoryProgrammer::prefault_pages(std::uintptr_t page_address, std::size_t page_size, bool write) {
		// std::cerr << "Prefaulting from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		// 		  << std::dec << " as write " << write << std::endl;
		this->madv_populate_latencies.start_event();

		if (page_address == 0) {
			return;
		}

		if (madvise(
				reinterpret_cast<void*>(page_address), page_size, (write) ? MADV_POPULATE_WRITE : MADV_POPULATE_READ
			) != 0) {
			std::cerr << "Failed to madvise(0x" << std::hex << page_address << ", " << page_size << ", "
					  << ((write) ? "MADV_POPULATE_WRITE" : "MADV_POPULATE_READ") << ")" << std::dec << std::endl;
			// throw std::system_error(errno, std::generic_category(), "madvise(MADV_POPULATE)");
		}
		this->madv_populate_latencies.finish_event();
		// std::cerr << "= Prefaulting from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		//           << std::dec << " as write " << write << std::endl;
	}

	void MemoryProgrammer::reclaim_pages(std::uintptr_t page_address, std::size_t page_size) {
		// std::cerr << "Reclaiming from 0x" << std::hex << page_address << " to 0x" << page_address + page_size
		// 		  << std::dec << std::endl;
		this->madv_reclaim_latencies.start_event();

		if (page_address == 0) {
			return;
		}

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
		iovecs.push_back(
			{pages_it->is_write_page_address(),
			 {reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size}}
		);
		++pages_it;

		for (; pages_it != pages.end(); ++pages_it) {
			std::pair<bool, struct iovec>& iov = iovecs.back();
			if (reinterpret_cast<std::uintptr_t>(iov.second.iov_base) + iov.second.iov_len ==
					static_cast<std::uintptr_t>(*pages_it) &&
				iov.first == pages_it->is_write_page_address()) {
				iov.second.iov_len += lib::page_size;
			} else {
				iovecs.push_back(
					{pages_it->is_write_page_address(),
					 {reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size}}
				);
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

	Buffered3POProgrammer::Buffered3POProgrammer(
		pid_t target_pid, std::uint32_t tid, std::size_t mem_limit_low, std::size_t mem_limit_high,
		std::size_t mem_limit_max, std::size_t prefetch_batch_size, std::weak_ptr<util::PriorityLock> madvise_lock,
		std::function<void()> pause_watching, std::function<void()> unpause_watching
	)
		: MemoryProgrammer(target_pid), tid(tid), oid(getoid(tid)), pkey(pkey_alloc(0, 0)), mem_limit_low(mem_limit_low),
		  mem_limit_high(mem_limit_high), mem_limit_max(mem_limit_max), batch_size(prefetch_batch_size),
		  madvise_lock(madvise_lock), pause_watching(pause_watching), unpause_watching(unpause_watching),
		  key_page_address(util::PageAddress::make_initial_page_address()), iteration_count(0),
		  programming_complete(false), swapout_read_page_buffer(), swapout_write_page_buffer(),
		  swapin_page_sets(2, {util::PageAddress::make_initial_page_address(), {}}),
		  swapout_page_sets(2, {util::PageAddress::make_initial_page_address(), {}}),
		  programmer_state(ProgrammerState::NORMAL), prev_rss_kb(0), prev_rss_kb_swapout(0), page_address_ipqueue(oid) {

		if (this->pkey == -1 || this->pkey == 0) {
			throw std::system_error(errno, std::generic_category(), "pkey_alloc()");
		}

		if (pthread_create_origin(
				&(this->async_handle_access_thread), nullptr,
				&Buffered3POProgrammer::async_handle_access_thread_func, this) != 0) {
			throw std::system_error(errno, std::generic_category(), "async_handle_access_thread_create");
		}
	}

	Buffered3POProgrammer::~Buffered3POProgrammer() {
		std::cout << "[Buffered 3PO Programmer] Exiting: ";
		if (this->programming_complete) {
			std::cout << "synchronized until the end" << std::endl;
		} else {
			std::cout << "lost synchronization" << std::endl;
		}
		if (pthread_cancel(this->async_handle_access_thread) != 0) {
			std::cerr << "Failed to cancel async handle access thread" << std::endl;
			pthread_kill(this->async_handle_access_thread, SIGKILL);
		}
		pthread_join(this->async_handle_access_thread, nullptr);
	}

	void Buffered3POProgrammer::handle_mem_overmax() {
		if (this->programmer_state == ProgrammerState::CLEAR) {
			this->clean_pages(lib::content_oblivious_memory_region_base, lib::content_oblivious_memory_region_size);
			this->reclaim_pages(lib::content_oblivious_memory_region_base, lib::content_oblivious_memory_region_size);
			this->swapout_read_page_buffer.clear();
			this->swapout_write_page_buffer.clear();
		}
	}

	std::pair<util::PageAddress, std::set<util::PageAddress>> Buffered3POProgrammer::generate_page_set() {
		if (this->programming_complete) {
			return {util::PageAddress::make_exiting_page_address(), {}};
		}

		this->iteration_count += 1;
		util::PageAddress iteration_indicator = util::PageAddress(this->iteration_count << lib::page_shift);
		iteration_indicator.mark_invalid_page_address();
		iteration_indicator.mark_iterating_page_address();
		this->swapout_read_page_buffer.push(iteration_indicator);
		this->swapout_write_page_buffer.push(iteration_indicator);

		std::set<util::PageAddress> page_set;
		util::PageAddress page_address = util::PageAddress::make_invalid_page_address();
		for (std::size_t i = 0; i <= this->batch_size || page_address.is_invalid_page_address(); i++) {
			if (!this->page_address_ipqueue.valid()) {
				page_address = util::PageAddress::make_exiting_page_address();
			} else {
				if (this->page_address_ipqueue.size() * 4 < this->page_address_ipqueue.capacity() * 3) {
					this->page_address_ipqueue.unpause();
					if (!this->wait_for_ipqueue(10000)) {
						std::cerr << "Failed to wait for ipqueue" << std::endl;
						page_address = util::PageAddress::make_exiting_page_address();
					}
				}

				if (this->page_address_ipqueue.size() > 0) {
					page_address = this->page_address_ipqueue.front();
					this->page_address_ipqueue.pop();
				}
			}

			if (page_address.is_exiting_page_address()) {
				this->programming_complete = true;
				break;
			}

			if (static_cast<std::uintptr_t>(page_address) == 0) {
				page_address.mark_invalid_page_address();
				continue;
			}

			if (i < this->batch_size) {
				page_set.insert(page_address);
			} else {
				if (!this->is_thread_local_page_address(static_cast<std::uintptr_t>(page_address))) {
					page_set.insert(page_address);
					page_address.mark_invalid_page_address();
				} else if (page_set.find(page_address) != page_set.end() || page_address == this->key_page_address) {
					page_address.mark_invalid_page_address();
				}
			}
		}

		if (page_set.find(page_address) != page_set.end()) {
			throw std::runtime_error("Future key page address shouldn't be in the future page set");
		}
		if (!this->is_thread_local_page_address(static_cast<std::uintptr_t>(page_address)) &&
			!page_address.is_invalid_page_address()) {
			throw std::runtime_error("Valid future key page address should be thread local address");
		}

		return {page_address, page_set};
	}

	void Buffered3POProgrammer::update_swapin_page_sets(std::map<std::string, std::any> args) {
		util::PageAddress page_access = any_cast<util::PageAddress>(args.at("page_access"));
		this->generate_page_set_latencies.start_event();
		std::pair<util::PageAddress, std::set<util::PageAddress>> prefaulted_page_set =
			std::move(this->swapin_page_sets.push(std::move(this->generate_page_set())));
		this->generate_page_set_latencies.finish_event();
		for (const auto& page_address : prefaulted_page_set.second) {
			if (page_address.is_write_page_address()) {
				this->swapout_write_page_buffer.push(page_address);
			} else {
				this->swapout_read_page_buffer.push(page_address);
			}
		}

		if (this->prefault_page_set().first == page_access) {
			this->prefault_page_set().first.mark_invalid_page_address();
			this->prefault_page_set().first.mark_skipped_page_address();
		}

		this->key_page_address = this->prefault_page_set().first;
		this->pkey_mprotect_latencies.start_event();
		pkey_mprotect(
			reinterpret_cast<void*>(static_cast<std::uintptr_t>(this->key_page_address)), lib::page_size, PROT_READ | PROT_WRITE, this->pkey
		);
		this->pkey_mprotect_latencies.finish_event();
	}

	std::size_t Buffered3POProgrammer::update_swapout_page_sets(std::map<std::string, std::any> args) {
		const std::size_t prefault_page_set_size = this->prefault_page_set().second.size();
		std::size_t rss_kb_swapout = 0;
		std::size_t check_counts = 0;
		// TODO: Inplement swapout_page_sets selection
		std::set<util::PageAddress> swapout_page_set;
		if (this->programmer_state == ProgrammerState::CLEANING) {
			while (check_counts < prefault_page_set_size * 2) {
				check_counts++;
				util::PageAddress page_address = this->swapout_read_page_buffer.front();
				std::uint32_t page_address_iteration = 0;
				if (page_address.is_iterating_page_address()) {
					page_address_iteration =
						static_cast<std::uint32_t>(static_cast<std::uintptr_t>(page_address) >> lib::page_shift);
					if (this->iteration_count - page_address_iteration < 2) {
						goto try_write_page;
					} else {
						this->swapout_read_page_buffer.pop();
						continue;
					}
				} else {
					this->swapout_read_page_buffer.pop();
					goto good_swapout_page;
				}
			try_write_page:
				page_address = this->swapout_write_page_buffer.front();
				if (page_address.is_iterating_page_address()) {
					page_address_iteration =
						static_cast<std::uint32_t>(static_cast<std::uintptr_t>(page_address) >> lib::page_shift);
					if (this->iteration_count - page_address_iteration < 2) {
						break;
					} else {
						this->swapout_write_page_buffer.pop();
						continue;
					}
				} else {
					this->swapout_write_page_buffer.pop();
					goto good_swapout_page;
				}
			good_swapout_page:
				swapout_page_set.insert(page_address);
				rss_kb_swapout += lib::page_size / 1024;
			}
		}
		this->swapout_page_sets.push({util::PageAddress::make_empty_page_address(), swapout_page_set});
		return rss_kb_swapout;
	}

	void Buffered3POProgrammer::process_prefetch_page_set(std::map<std::string, std::any> args) {
		if (this->prefetch_page_set().first.is_invalid_page_address()) {
			return;
		}
		std::vector<struct iovec> iovecs;
		merge_pages(this->prefetch_page_set().second, iovecs);
		for (struct iovec& iov : iovecs) {
			this->prefetch_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
		}
		this->prefetch_pages(static_cast<std::uintptr_t>(this->prefetch_page_set().first), lib::page_size);
		this->prefetch_page_set().first.mark_prefetched_page_address();
	}

	void Buffered3POProgrammer::process_prefault_page_set(std::map<std::string, std::any> args) {
		if (this->prefault_page_set().first.is_invalid_page_address() &&
			!this->prefault_page_set().first.is_skipped_page_address() &&
			!this->prefault_page_set().first.is_exiting_page_address()) {
			return;
		}
		if (this->prefault_page_set().second.empty()) {
			return;
		}
		util::PageAddress page_access = any_cast<util::PageAddress>(args.at("page_access"));
		std::vector<std::pair<bool, struct iovec>> iovecs;
		std::set<util::PageAddress> page_set = this->prefault_page_set().second;
		page_set.erase(page_access);
		page_set.erase(this->prefault_page_set().first);
		merge_pages_rw(page_set, iovecs);
		{
			for (std::pair<bool, struct iovec>& iov : iovecs) {
				this->prefault_pages(
					reinterpret_cast<std::uintptr_t>(iov.second.iov_base), iov.second.iov_len, iov.first
				);
			}
		}
	}

	void Buffered3POProgrammer::process_clean_page_set(std::map<std::string, std::any> args) {
		if (this->clean_page_set().first.is_invalid_page_address()) {
			return;
		}
		std::vector<struct iovec> iovecs;
		std::set<util::PageAddress> page_set = this->clean_page_set().second;
		if (page_set.empty()) {
			return;
		}
		merge_pages(page_set, iovecs);
		for (struct iovec& iov : iovecs) {
			this->clean_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
		}
		this->clean_page_set().first.mark_cleaned_page_address();
		return;
	}

	void Buffered3POProgrammer::process_reclaim_page_set(std::map<std::string, std::any> args) {
		if (this->reclaim_page_set().first.is_invalid_page_address() ||
			!this->clean_page_set().first.is_cleaned_page_address()) {
			return;
		}
		std::vector<struct iovec> iovecs;
		merge_pages(this->reclaim_page_set().second, iovecs);
		for (struct iovec& iov : iovecs) {
			this->reclaim_pages(reinterpret_cast<std::uintptr_t>(iov.iov_base), iov.iov_len);
		}
		return;
	}

	void Buffered3POProgrammer::set_programmer_state(std::size_t rss_kb) {
		if (rss_kb > this->mem_limit_max) {
			this->programmer_state = ProgrammerState::CLEAR;
			return;
		}
		if (rss_kb < this->mem_limit_low) {
			this->programmer_state = ProgrammerState::NORMAL;
			return;
		}
		if (rss_kb > this->mem_limit_high) {
			this->programmer_state = ProgrammerState::CLEANING;
			return;
		}
	}

	void Buffered3POProgrammer::handle_access(util::PageAddress page_access) {
		// std::cerr << "handling access to page 0x" << std::hex << page_access << " with key page 0x"
		// 		  << this->key_page_address << std::dec << " write " << page_access.is_write_page_address()
		// 		  << " when swapout buffer size is "
		// 		  << this->swapout_read_page_buffer.size() + this->swapout_write_page_buffer.size() << " at tid "
		// 		  << this->tid << std::endl;

		std::size_t rss_kb = get_rss_kb(true);
		this->set_programmer_state(rss_kb);
		this->handle_mem_overmax();

		if (this->key_page_address.is_initial_page_address() || this->key_page_address == page_access) {
			std::size_t rss_kb_swapout = 0;
			do {
				this->update_swapin_page_set_latencies.start_event();
				this->update_swapin_page_sets({{"page_access", page_access}});
				this->update_swapin_page_set_latencies.finish_event();

				this->prefetch_latencies.start_event();
				this->madvise_lock_low();
				this->process_prefetch_page_set({});
				this->madvise_unlock_low();
				this->prefetch_latencies.finish_event();

				this->prefault_latencies.start_event();
				this->madvise_lock_low();
				this->process_prefault_page_set({{"page_access", page_access}});
				this->madvise_unlock_low();
				this->prefault_latencies.finish_event();

				this->update_swapout_page_set_latencies.start_event();
				rss_kb_swapout += this->update_swapout_page_sets({});
				this->update_swapout_page_set_latencies.finish_event();

				this->clean_latencies.start_event();
				this->madvise_lock_low();
				this->process_clean_page_set({});
				this->madvise_unlock_low();
				this->clean_latencies.finish_event();

				this->reclaim_latencies.start_event();
				this->madvise_lock_low();
				this->process_reclaim_page_set({});
				this->madvise_unlock_low();
				this->reclaim_latencies.finish_event();
			} while (this->key_page_address.is_invalid_page_address() &&
					 (this->key_page_address.is_skipped_page_address() ||
					  this->key_page_address.is_initial_page_address()) &&
					 !this->key_page_address.is_exiting_page_address());
			this->prev_rss_kb = rss_kb;
			this->prev_rss_kb_swapout = rss_kb_swapout;
		} else {
			// std::cerr << "key page address 0x" << std::hex << this->key_page_address << " does not match page access
			// 0x"
			//           << page_access << std::dec << std::endl;
		}
	}

	void Buffered3POProgrammer::async_handle_access_with_callback(util::PageAddress page_access, std::function<void()> callback) {
		this->async_handle_access_queue.push({page_access, callback});
	}

	void *Buffered3POProgrammer::async_handle_access_thread_func(void* arg) {
		Buffered3POProgrammer* programmer = reinterpret_cast<Buffered3POProgrammer*>(arg);
		std::uint32_t cpuid = memprog::get_thread_affinity_cpuid(programmer->gettargettid());
		memprog::set_thread_affinity_cpuid(pthread_self(), cpuid);

		std::cerr << "[Buffered 3PO Programmer] Async handle access for thread " << programmer->gettargettid() << " started on CPU " << cpuid << std::endl;

		while (true) {
			pthread_testcancel();

			if (programmer->async_handle_access_queue.empty()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				continue;
			}
			std::pair<util::PageAddress, std::function<void()>> item = programmer->async_handle_access_queue.pop();
			programmer->handle_access(item.first);
			item.second();
		}
	}

	void Buffered3POProgrammer::finish() {
	}

	void Buffered3POProgrammer::bootstrap() {
		if (!this->wait_for_ipqueue(100000)) {
			std::cerr << "Failed to wait for ipqueue" << std::endl;
			return;
		}

		util::PageAddress page_access = util::PageAddress::make_initial_page_address();
		do {
			this->update_swapin_page_sets({{"page_access", page_access}});
			this->process_prefetch_page_set({});
			this->process_prefault_page_set({{"page_access", page_access}});
			this->update_swapout_page_sets({});
			this->process_clean_page_set({});
			this->process_reclaim_page_set({});
		} while (this->key_page_address.is_invalid_page_address() &&
				 (this->key_page_address.is_skipped_page_address() || this->key_page_address.is_initial_page_address()
				 ) &&
				 !this->key_page_address.is_exiting_page_address());
	}
}
