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
#include "util/streamstats.hpp"

namespace osprey::memprog {
	/**
	 * @brief Wraps a userfaultfd file descriptor.
	 *
	 */
	class PageFaultWatcher {
	public:
		PageFaultWatcher(const std::string& label = "", bool print_stats = false);
		virtual ~PageFaultWatcher();

		void watch_virtual_address_range(void* address, std::size_t length);

		void unwatch_virtual_address_range(void* address, std::size_t length);

		bool handle_pending_faults(std::size_t batch_size = userfaultfd_batch_size);

		inline int get_userfaultfd_fd() const {
			return this->fault_fd;
		}

		void send_on_unix_socket(int unix_fd);
		static PageFaultWatcher
		receive_from_unix_socket(int unix_fd, const std::string& label = "", bool print_stats = false);

		void finish();
		void set_handler_factory(std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory);

	private:
		PageFaultWatcher(int userfaultfd_fd, const std::string& label = "", bool print_stats = false);

		static constexpr const std::size_t userfaultfd_batch_size = 8;

		int fault_fd;
		util::DisjointLatencyStreamStats page_fault_latencies;
		util::DisjointLatencyStreamStats total_uffd_latencies;
		util::DisjointLatencyStreamStats continue_uffd_latencies;
		util::DisjointLatencyStreamStats zeropage_uffd_latencies;

		std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>> programmers;
		std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory;
	};

	void handle_page_faults(
		PageFaultWatcher& watcher, int exit_fd, std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory
	);
}

#endif
