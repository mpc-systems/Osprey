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
	class PageFaultWatcher {
	public:
		PageFaultWatcher();

		virtual ~PageFaultWatcher() = default;

		virtual void watch_range(void* address, std::size_t length) = 0;
		virtual void unwatch_range(void* address, std::size_t length) = 0;
		virtual void pause_watching() = 0;
		virtual void unpause_watching() = 0;
		virtual void add_page_fault(int tid, std::pair<std::uint64_t, util::PageAddress> page_address) = 0;
		virtual void handle_page_faults() = 0;
		virtual void finish() = 0;

		void set_handler_factory(std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory);
		void exit();
		bool exited() const;

		util::SPSCQueueFixed<std::pair<std::uint64_t, util::PageAddress>> recorded_accesses;
		std::deque<std::pair<std::uint64_t, util::PageAddress>> faulted_accesses;

	protected:
		virtual bool handle_pending_faults(std::size_t batch_size) = 0;

		std::unique_ptr<AccessHandler>& get_handler(int tid);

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

		virtual void watch_range(void* address, std::size_t length) override;
		virtual void unwatch_range(void* address, std::size_t length) override;
		virtual void pause_watching() override;
		virtual void unpause_watching() override;
		virtual void add_page_fault(int tid, std::pair<std::uint64_t, util::PageAddress> page_address) override;
		virtual void handle_page_faults() override;
		virtual void finish() override;

	private:
		virtual bool handle_pending_faults(std::size_t batch_size) override;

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

		virtual void watch_range(void* address, std::size_t length) override;
		virtual void unwatch_range(void* address, std::size_t length) override;
		virtual void pause_watching() override;
		virtual void unpause_watching() override;
		virtual void add_page_fault(int tid, std::pair<std::uint64_t, util::PageAddress> page_address) override;
		virtual void handle_page_faults() override;
		virtual void finish() override;

	private:
		virtual bool handle_pending_faults(std::size_t batch_size) override;
	};

	void access_range(std::uint32_t tid, std::uint64_t timestamp, void* address, std::size_t length);
}

#endif
