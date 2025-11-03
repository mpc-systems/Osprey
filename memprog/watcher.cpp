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

#include "memprog/watcher.hpp"

#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <boost/io/ios_state.hpp>
#include <iostream>
#include <system_error>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/programmer.hpp"
#include "memprog/tracer.hpp"
#include "pftracer/pftracerwrapper.hpp"

namespace osprey::memprog {
	PageFaultWatcher::PageFaultWatcher() : exit_(false) {
	}

	PageFaultWatcher::~PageFaultWatcher() {
	}

	int PageFaultWatcher::getpkey(std::uint32_t tid) {
		return this->get_handler(tid)->getpkey();
	}

	void
	PageFaultWatcher::set_handler_factory(std::function<std::unique_ptr<AccessHandler>(std::uint32_t)> handler_factory
	) {
		this->handler_factory_ = handler_factory;
	}

	void PageFaultWatcher::exit() {
		this->exit_.store(true);
	}

	bool PageFaultWatcher::exited() const {
		return this->exit_.load();
	}

	std::unique_ptr<AccessHandler>& PageFaultWatcher::get_handler(std::uint32_t tid) {
		std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>>::iterator handler_it =
			this->handlers_.find(tid);
		if (handler_it == this->handlers_.end()) {
			handler_it = this->handlers_.insert(handler_it, {tid, this->create_handler(tid)});
		}
		return handler_it->second;
	}

	std::unique_ptr<AccessHandler> PageFaultWatcher::create_handler(std::uint32_t tid) {
		return this->handler_factory_(tid);
	}

	static std::unique_ptr<PageFaultWatcher> create_watcher() {
		const lib::Environment& env = lib::Environment::get();

		if (env.is_programmed_mode()) {
			return create_uffd_watcher();
		} else if (env.is_speculative_mode()) {
			return create_record_watcher();
		} else {
			return nullptr;
		}
	}

	static std::unique_ptr<PageFaultWatcher> watcher = create_watcher();

	void
	access_page(std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source) {
		watcher->access_page(tid, page_address, source);
	}

	void watch_range(void* address, std::size_t length) {
		watcher->watch_range(address, length);
	}

	void unwatch_range(void* address, std::size_t length) {
		watcher->unwatch_range(address, length);
	}

	void bootstrap_thread(std::uint32_t tid) {
		if (watcher != nullptr) {
			watcher->bootstrap_thread(tid);
		}
	}

	void clear_stats() {
		if (watcher != nullptr) {
			watcher->clear_stats();
		}
	}

	int getpkey(int tid) {
		return watcher->getpkey(tid);
	}
}
