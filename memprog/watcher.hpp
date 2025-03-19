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

#ifndef OSPREY_MEMPROG_WATCHER_HPP_
#define OSPREY_MEMPROG_WATCHER_HPP_

#include <cstdlib>
#include <functional>

#include "memprog/handler.hpp"
#include "util/spscqueue.hpp"
#include "util/streamstats.hpp"

namespace osprey::memprog {
	enum PageAccessSource {
		RECORD = 0,
		EBPF = 1,
		UFFD = 2
	};

	class PageFaultWatcher {
	public:
		PageFaultWatcher();

		virtual ~PageFaultWatcher() = default;

		virtual void watch_range(void* address, std::size_t length) = 0;
		virtual void unwatch_range(void* address, std::size_t length) = 0;
		virtual void pause_watching() = 0;
		virtual void unpause_watching() = 0;
		virtual void handle_page_faults() = 0;
		virtual void finish() = 0;
		virtual void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) = 0;

		void set_handler_factory(std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory);
		void exit();
		bool exited() const;

	protected:
		std::unique_ptr<AccessHandler>& get_handler(int tid);
		std::thread watcher_thread;

	private:
		std::unique_ptr<AccessHandler> create_handler(int tid);

		std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>> handlers_;
		std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory_;
		std::atomic<bool> exit_;
	};

	/**
	 * @brief Wraps a userfaultfd file descriptor.
	 *
	 */
	class UFFDWatcher : public PageFaultWatcher {
	public:
		UFFDWatcher(const std::string& label = "");
		virtual ~UFFDWatcher();

		void watch_range(void* address, std::size_t length) override;
		void unwatch_range(void* address, std::size_t length) override;
		void pause_watching() override;
		void unpause_watching() override;
		void handle_page_faults() override;
		void finish() override;
		void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) override;

	private:
		bool handle_pending_faults();
		void setup_watcher_thread();

		int fault_fd;
		util::DisjointLatencyStreamStats page_fault_latencies;
		util::DisjointLatencyStreamStats total_uffd_latencies;
		util::DisjointLatencyStreamStats continue_uffd_latencies;
		util::DisjointLatencyStreamStats zeropage_uffd_latencies;
	};

	class RecordWatcher : public PageFaultWatcher {
	public:
		RecordWatcher();
		virtual ~RecordWatcher();

		void watch_range(void* address, std::size_t length) override;
		void unwatch_range(void* address, std::size_t length) override;
		void pause_watching() override;
		void unpause_watching() override;
		void handle_page_faults() override;
		void finish() override;
		void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) override;

	private:
		template <bool force>
		std::size_t handle_pending_faults(std::unique_ptr<AccessHandler>& handler, std::uint64_t timestamp);
		void setup_watcher_thread();

		util::SPSCQueueFixed<std::pair<std::uint64_t, util::PageAddress>> recorded_accesses;
		std::deque<std::pair<std::uint64_t, util::PageAddress>> faulted_accesses;
	};

	void
	access_page(std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source);
	void watch_range(void* address, std::size_t length);
	void unwatch_range(void* address, std::size_t length);
}

#endif
