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

		virtual ~PageFaultWatcher();

		virtual void watch_range(void* address, std::size_t length) = 0;
		virtual void unwatch_range(void* address, std::size_t length) = 0;
		virtual void pause_watching() = 0;
		virtual void unpause_watching() = 0;
		virtual void handle_page_faults() = 0;
		virtual void finish() = 0;
		virtual void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) = 0;
		virtual void bootstrap_thread(std::uint32_t tid) = 0;
		virtual void clear_stats() = 0;

		int getpkey(std::uint32_t tid);
		void set_handler_factory(std::function<std::unique_ptr<AccessHandler>(std::uint32_t)> handler_factory);
		void exit();
		bool exited() const;

	protected:
		std::unique_ptr<AccessHandler>& get_handler(std::uint32_t tid);
		pthread_t watcher_thread;
		std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>> handlers_;

	private:
		std::unique_ptr<AccessHandler> create_handler(std::uint32_t tid);

		std::function<std::unique_ptr<AccessHandler>(std::uint32_t)> handler_factory_;
		std::atomic<bool> exit_;
	};

	std::unique_ptr<PageFaultWatcher> create_uffd_watcher();
	std::unique_ptr<PageFaultWatcher> create_record_watcher();

	void
	access_page(std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source);
	void watch_range(void* address, std::size_t length);
	void unwatch_range(void* address, std::size_t length);
	void bootstrap_thread(std::uint32_t tid);
	void clear_stats();
	int getpkey(int tid);
}

#endif
