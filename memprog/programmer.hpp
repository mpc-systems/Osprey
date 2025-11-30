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
#include "lib/page_allocator.hpp"
#include "memprog/circbuffer.hpp"
#include "memprog/handler.hpp"
#include "memprog/threadhook.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"
#include "util/fifoset.hpp"
#include "util/ringqueue.hpp"
#include "util/streamstats.hpp"
#include "util/prioritylock.hpp"

namespace osprey::memprog {
	enum ProgrammerState {
		NORMAL,
		CLEANING,
		CLEAR
	};

	const std::size_t max_supported_threads = 16;

	class MemoryProgrammer : public AccessHandler {
	public:
		MemoryProgrammer(pid_t target_pid);
		virtual ~MemoryProgrammer();
		void clean_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);

		virtual void clear_stats() override {
			this->clean_latencies.clear();
			this->reclaim_latencies.clear();
			this->prefetch_latencies.clear();
			this->prefault_latencies.clear();
			this->madv_willneed_latencies.clear();
			this->madv_pageout_latencies.clear();
			this->madv_reclaim_latencies.clear();
			this->madv_populate_latencies.clear();
			this->update_swapin_page_set_latencies.clear();
			this->update_swapout_page_set_latencies.clear();
			this->generate_page_set_latencies.clear();
			this->pkey_mprotect_latencies.clear();
		}

	protected:
		void prefetch_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);
		void prefault_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size, bool write = false);
		void reclaim_pages(std::uintptr_t page_address, std::size_t page_size = lib::page_size);

		util::DisjointLatencyStreamStats clean_latencies;
		util::DisjointLatencyStreamStats reclaim_latencies;
		util::DisjointLatencyStreamStats prefetch_latencies;
		util::DisjointLatencyStreamStats prefault_latencies;

		util::DisjointLatencyStreamStats madv_willneed_latencies;
		util::DisjointLatencyStreamStats madv_populate_latencies;
		util::DisjointLatencyStreamStats madv_pageout_latencies;
		util::DisjointLatencyStreamStats madv_reclaim_latencies;

		util::DisjointLatencyStreamStats update_swapin_page_set_latencies;
		util::DisjointLatencyStreamStats update_swapout_page_set_latencies;

		util::DisjointLatencyStreamStats generate_page_set_latencies;
		util::DisjointLatencyStreamStats pkey_mprotect_latencies;
	private:
		int target_fd;
		int pagemap_fd;
	};

	void merge_pages(const std::set<util::PageAddress>& pages, std::vector<struct iovec>& iovecs);
	void merge_pages_rw(const std::set<util::PageAddress>& pages, std::vector<std::pair<bool, struct iovec>>& iovecs);

	class Buffered3POProgrammer : public MemoryProgrammer {
	public:
		Buffered3POProgrammer(
			pid_t target_pid, std::uint32_t tid, std::size_t mem_limit_low, std::size_t mem_limit_high,
			std::size_t mem_limit_max, std::size_t prefetch_batch_size, std::weak_ptr<util::PriorityLock> madvise_lock,
			std::function<void()> pause_watching, std::function<void()> unpause_watching
		);
		virtual ~Buffered3POProgrammer();

		void handle_access(util::PageAddress page_access) override;
		void async_handle_access_with_callback(util::PageAddress page_address, std::function<void()> callback) override;
		void finish() override;
		void bootstrap() override;

		int getpkey() override {
			return this->pkey;
		}

		inline util::PageAddress get_key_page_address() const {
			return this->key_page_address;
		}

		int gettargettid() const {
			return this->tid;
		}

	private:
		const std::uint32_t tid;
		const std::uint32_t oid;
		const std::int32_t pkey;

		const std::size_t mem_limit_low;
		const std::size_t mem_limit_high;
		const std::size_t mem_limit_max;
		const std::size_t batch_size;

		const std::function<void()> pause_watching;
		const std::function<void()> unpause_watching;

		util::PageAddress key_page_address;
		std::uint32_t iteration_count;

		/* If true, done processing the entire trace. */
		bool programming_complete;

		util::FIFOSet<util::PageAddress> swapout_read_page_buffer;
		util::FIFOSet<util::PageAddress> swapout_write_page_buffer;

		util::RingQueue<std::pair<util::PageAddress, std::set<util::PageAddress>>> swapin_page_sets;
		util::RingQueue<std::pair<util::PageAddress, std::set<util::PageAddress>>> swapout_page_sets;

		ProgrammerState programmer_state;
		std::size_t prev_rss_kb;
		std::size_t prev_rss_kb_swapout;

		util::InterProcessQueue<util::PageAddress, false> page_address_ipqueue;

		pthread_t async_handle_access_thread;
		util::SPSCQueue<std::pair<util::PageAddress, std::function<void()>>> async_handle_access_queue;

		std::weak_ptr<util::PriorityLock> madvise_lock;

		inline std::pair<util::PageAddress, std::set<util::PageAddress>>& prefetch_page_set() {
			return this->swapin_page_sets[this->swapin_page_sets.capacity() - 1];
		}

		inline std::pair<util::PageAddress, std::set<util::PageAddress>>& prefault_page_set() {
			return this->swapin_page_sets[0];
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
			return this->swapin_page_sets[0];
		}

		inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& clean_page_set() const {
			return this->swapout_page_sets[this->swapout_page_sets.capacity() - 1];
		}

		inline const std::pair<util::PageAddress, std::set<util::PageAddress>>& reclaim_page_set() const {
			return this->swapout_page_sets[0];
		}

		std::size_t get_rss_kb(bool force_update);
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

		std::pair<util::PageAddress, std::set<util::PageAddress>>
		get_unmap_page_address(const std::set<util::PageAddress>& generated_page_set);
		std::set<util::PageAddress> get_unmap_page_set(std::set<util::PageAddress>& page_set);
		std::pair<util::PageAddress, std::set<util::PageAddress>> generate_page_set();
		void update_swapin_page_sets(std::map<std::string, std::any> args);
		std::size_t update_swapout_page_sets(std::map<std::string, std::any> args);
		static void *async_handle_access_thread_func(void *arg);

		inline bool wait_for_ipqueue(const std::int64_t timeout) {
			std::int64_t count = 0;
			if (!this->page_address_ipqueue.valid()) {
				return false;
			}
			while (this->page_address_ipqueue.size() == 0) {
				count++;
				if (timeout >= 0 && count > timeout) {
					return false;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return true;
		}

		inline bool is_thread_local_page_address(std::uintptr_t page_address) const {
			return (
				page_address >= (lib::content_oblivious_memory_region_base +
								 (lib::content_oblivious_memory_region_size / max_supported_threads) * this->oid) &&
				page_address < (lib::content_oblivious_memory_region_base +
								(lib::content_oblivious_memory_region_size / max_supported_threads) * (this->oid + 1))
			);
		}

		inline void madvise_lock_low() {
			if (auto lock = this->madvise_lock.lock()) {
				lock->lock_low();
			}
		}

		inline void madvise_unlock_low() {
			if (auto lock = this->madvise_lock.lock()) {
				lock->unlock_low();
			}
		}
	};
}

#endif
