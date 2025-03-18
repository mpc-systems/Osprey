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

namespace osprey::memprog {
	PageFaultWatcher::PageFaultWatcher() : exit_(false) {
	}

	void PageFaultWatcher::set_handler_factory(std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory
	) {
		this->handler_factory_ = handler_factory;
	}

	void PageFaultWatcher::exit() {
		this->exit_.store(true);
	}

	bool PageFaultWatcher::exited() const {
		return this->exit_.load();
	}

	std::unique_ptr<AccessHandler>& PageFaultWatcher::get_handler(int tid) {
		std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>>::iterator handler_it =
			this->handlers_.find(tid);
		if (handler_it == this->handlers_.end()) {
			handler_it = this->handlers_.insert(handler_it, {tid, this->create_handler(tid)});
		}
		return handler_it->second;
	}

	std::unique_ptr<AccessHandler> PageFaultWatcher::create_handler(int tid) {
		return this->handler_factory_(tid, lib::memprog_fd);
	}

	UFFDWatcher::UFFDWatcher(const std::string& label)
		: PageFaultWatcher(), page_fault_latencies(label + "Page Fault", true),
		  continue_uffd_latencies(label + "Continue-UFFD", true),
		  zeropage_uffd_latencies(label + "ZeroPage-UFFD", true), total_uffd_latencies(label + "Total UFFD", true) {
		this->fault_fd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK);
		if (this->fault_fd == -1) {
			throw std::system_error(errno, std::generic_category(), "syscall(SYS_userfaultfd)");
		}

		struct uffdio_api api_info;
		api_info.api = UFFD_API;
		api_info.features = UFFD_FEATURE_THREAD_ID;
		if (ioctl(this->fault_fd, UFFDIO_API, &api_info) != 0) {
			close(this->fault_fd);
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_API)");
		}
	}

	UFFDWatcher::~UFFDWatcher() {
		close(this->fault_fd);
	}

	void UFFDWatcher::watch_range(void* address, std::size_t length) {
		struct uffdio_register register_info;
		register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
		register_info.range.len = length;
		register_info.mode = UFFDIO_REGISTER_MODE_MISSING | UFFDIO_REGISTER_MODE_MINOR;
		if (ioctl(this->fault_fd, UFFDIO_REGISTER, &register_info) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_REGISTER)");
		}
	}

	void UFFDWatcher::unwatch_range(void* address, std::size_t length) {
		struct uffdio_range range_info;
		range_info.start = reinterpret_cast<std::uintptr_t>(address);
		range_info.len = length;
		if (ioctl(this->fault_fd, UFFDIO_UNREGISTER, &range_info) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNREGISTER)");
		}
	}

	bool UFFDWatcher::handle_pending_faults(std::size_t batch_size) {
		this->total_uffd_latencies.start_event();

		struct uffd_msg msgs[batch_size];
		ssize_t read_size = read(this->fault_fd, msgs, sizeof(msgs));
		if (read_size == 0) {
			std::cerr << "EOF on userfaultfd fd" << std::endl;
			return true;
		} else if (read_size == -1) {
			throw std::system_error(errno, std::generic_category(), "read");
		} else if (read_size % sizeof(msgs[0]) != 0) {
			throw std::runtime_error("Unexpected length of read from userfaultfd fd: " + std::to_string(read_size));
		}

		for (std::size_t i = 0; i * sizeof(msgs[0]) != read_size; i++) {
			struct uffd_msg& msg = msgs[i];

			std::uint32_t ptid = msg.arg.pagefault.feat.ptid;

			if (msg.event != UFFD_EVENT_PAGEFAULT) {
				throw std::runtime_error(
					"Unexpected userfaultfd event type: " + std::to_string(static_cast<int>(msg.event))
				);
			}

			this->page_fault_latencies.start_event();
			util::PageAddress page_address(msg.arg.pagefault.address);
			if (msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WRITE) {
				page_address.mark_write_page_address();
			}
			this->get_handler(ptid)->handle_access(page_address);
			this->page_fault_latencies.finish_event();

			if ((msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_MINOR) != 0) {
				struct uffdio_continue continue_info;
				continue_info.range.start = msg.arg.pagefault.address;
				continue_info.range.len = osprey::lib::page_size;
				continue_info.mode = 0;

				this->continue_uffd_latencies.start_event();
				if (ioctl(this->fault_fd, UFFDIO_CONTINUE, &continue_info) == -1) {
					if (errno == ESRCH) {
						/* Process exited. */
						return true;
					} else {
						throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_CONTINUE)");
					}
				}
				this->continue_uffd_latencies.finish_event();
			} else {
				struct uffdio_zeropage zeropage_info;
				zeropage_info.range.start = msg.arg.pagefault.address;
				zeropage_info.range.len = lib::page_size;
				zeropage_info.mode = 0;

				this->zeropage_uffd_latencies.start_event();
				if (ioctl(this->fault_fd, UFFDIO_ZEROPAGE, &zeropage_info) == -1) {
					if (errno == ESRCH) {
						/* Process exited. */
						return true;
					} else {
						throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_ZEROPAGE)");
					}
				}
				this->zeropage_uffd_latencies.finish_event();
			}
		}

		this->total_uffd_latencies.finish_event();

		return false;
	}

	void UFFDWatcher::pause_watching() {
		if (ioctl(this->fault_fd, UFFDIO_PAUSE, nullptr) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_PAUSE)");
		}
	}

	void UFFDWatcher::unpause_watching() {
		if (ioctl(this->fault_fd, UFFDIO_UNPAUSE, nullptr) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNPAUSE)");
		}
	}

	void UFFDWatcher::add_page_fault(int tid, std::pair<std::uint64_t, util::PageAddress> page_address) {
	}

	void UFFDWatcher::handle_page_faults() {
		struct pollfd poll_fds[1];

		poll_fds[0].fd = this->fault_fd;
		poll_fds[0].events = POLLIN;

		while (!this->exited()) {
			int rv = poll(poll_fds, 1, 10);
			if (rv == -1) {
				throw std::system_error(errno, std::generic_category(), "poll");
			}
			if (rv == 0) {
				continue;
			}

			if (poll_fds[0].revents != 0) {
				if (poll_fds[0].revents != POLLIN) {
					std::cerr << "Unexpected poll flags on userfaultfd file descriptor: " << std::hex << "0x"
							  << poll_fds[0].revents << std::dec << std::endl;
					return;
				}

				if (this->handle_pending_faults(8)) {
					goto exit;
				}
			}
		}

	exit:
		this->finish();
	}

	// TODO: Implement this function.
	void UFFDWatcher::finish() {
	}

	RecordWatcher::RecordWatcher() : PageFaultWatcher() {
	}

	RecordWatcher::~RecordWatcher() {
	}

	void RecordWatcher::watch_range(void* address, std::size_t length) {
		(void) address;
		(void) length;
	}

	void RecordWatcher::unwatch_range(void* address, std::size_t length) {
		(void) address;
		(void) length;
	}

	void RecordWatcher::pause_watching() {
	}

	void RecordWatcher::unpause_watching() {
	}

	void RecordWatcher::add_page_fault(int tid, std::pair<std::uint64_t, util::PageAddress> page_address) {
	}

	void RecordWatcher::handle_page_faults() {
	}

	void RecordWatcher::finish() {
	}

	bool RecordWatcher::handle_pending_faults(std::size_t batch_size) {
		(void) batch_size;
		return false;
	}
}
