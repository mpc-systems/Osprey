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
	PageFaultWatcher::PageFaultWatcher(const std::string& label)
		: page_fault_latencies(label + "Page Fault", true), continue_uffd_latencies(label + "Continue-UFFD", true),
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

	PageFaultWatcher::PageFaultWatcher(int userfaultfd_fd, const std::string& label)
		: fault_fd(userfaultfd_fd), page_fault_latencies(label + "Page Fault", true),
		  total_uffd_latencies(label + "Total UFFD", true) {
	}

	PageFaultWatcher::~PageFaultWatcher() {
		close(this->fault_fd);
	}

	void PageFaultWatcher::watch_virtual_address_range(void* address, std::size_t length) {
		struct uffdio_register register_info;
		register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
		register_info.range.len = length;
		register_info.mode = UFFDIO_REGISTER_MODE_MISSING | UFFDIO_REGISTER_MODE_MINOR;
		if (ioctl(this->fault_fd, UFFDIO_REGISTER, &register_info) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_REGISTER)");
		}
	}

	void PageFaultWatcher::unwatch_virtual_address_range(void* address, std::size_t length) {
		struct uffdio_range range_info;
		range_info.start = reinterpret_cast<std::uintptr_t>(address);
		range_info.len = length;
		if (ioctl(this->fault_fd, UFFDIO_UNREGISTER, &range_info) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNREGISTER)");
		}
	}

	bool PageFaultWatcher::handle_pending_faults(std::size_t batch_size) {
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
			std::unordered_map<std::uint32_t, std::unique_ptr<AccessHandler>>::iterator handler_it =
				this->programmers.find(ptid);
			if (handler_it == this->programmers.end()) {
				handler_it = this->programmers.insert(handler_it, {ptid, this->handler_factory(ptid, lib::memprog_fd)});
			}
			handler_it->second->handle_access(page_address);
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

	void PageFaultWatcher::pause_watching() {
		if (ioctl(this->fault_fd, UFFDIO_PAUSE, nullptr) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_PAUSE)");
		}
	}

	void PageFaultWatcher::unpause_watching() {
		if (ioctl(this->fault_fd, UFFDIO_UNPAUSE, nullptr) != 0) {
			throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNPAUSE)");
		}
	}

	void handle_page_faults(
		PageFaultWatcher& watcher, int exit_fd, std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory
	) {
		watcher.set_handler_factory(handler_factory);

		struct pollfd poll_fds[2];

		poll_fds[0].fd = watcher.get_userfaultfd_fd();
		poll_fds[0].events = POLLIN;

		poll_fds[1].fd = exit_fd;
		poll_fds[1].events = POLLIN;

		for (;;) {
			int rv = poll(poll_fds, 2, -1);
			if (rv == -1) {
				throw std::system_error(errno, std::generic_category(), "poll");
			}

			if (poll_fds[0].revents != 0) {
				if (poll_fds[0].revents != POLLIN) {
					std::cerr << "Unexpected poll flags on userfaultfd file descriptor: " << std::hex << "0x"
							  << poll_fds[0].revents << std::dec << std::endl;
					return;
				}

				if (watcher.handle_pending_faults()) {
					goto exit;
				}
			}

			if (poll_fds[1].revents != 0) {
				/* Exit signal */
				goto exit;
			}
		}

	exit:
		watcher.finish();
	}

	// TODO: Implement this function.
	void PageFaultWatcher::finish() {
	}

	void PageFaultWatcher::set_handler_factory(std::function<std::unique_ptr<AccessHandler>(int, int)> handler_factory
	) {
		this->handler_factory = handler_factory;
	}
}
