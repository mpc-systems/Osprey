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
		this->setup_watcher_thread();
		this->watcher_thread = std::thread(std::bind(&UFFDWatcher::handle_page_faults, this));
	}

	UFFDWatcher::~UFFDWatcher() {
		close(this->fault_fd);
		this->exit();
		this->watcher_thread.join();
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

	bool UFFDWatcher::handle_pending_faults() {
		this->total_uffd_latencies.start_event();

		struct uffd_msg msg;
		ssize_t read_size = read(this->fault_fd, &msg, sizeof(msg));
		if (read_size == 0) {
			std::cerr << "EOF on userfaultfd fd" << std::endl;
			return true;
		} else if (read_size == -1) {
			throw std::system_error(errno, std::generic_category(), "read");
		} else if (read_size % sizeof(msg) != 0) {
			throw std::runtime_error("Unexpected length of read from userfaultfd fd: " + std::to_string(read_size));
		}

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

	void UFFDWatcher::access_page(
		std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
	) {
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

				if (this->handle_pending_faults()) {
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

	void UFFDWatcher::setup_watcher_thread() {
		try {
			switch (lib::Environment::get().get_programming_algorithm()) {
			case lib::ProgrammingAlgorithm::Unset:
				return;
			case lib::ProgrammingAlgorithm::WatchOnly: {
				if (close(lib::memprog_fd) != 0) {
					lib::osprey_fail_perror("close(memprog_fd)");
				}
				this->set_handler_factory([](int, int) {
					return std::make_unique<memprog::NoOpSinkHandler>();
				});
				break;
			}
			case lib::ProgrammingAlgorithm::WatchDebug: {
				if (close(lib::memprog_fd) != 0) {
					lib::osprey_fail_perror("close(memprog_fd)");
				}
				this->set_handler_factory([](int, int) {
					std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<memprog::NoOpSinkHandler>();
					return std::make_unique<memprog::DebugAccessHandler>("Page Fault", std::move(no_op_handler));
				});
				break;
			}
			case lib::ProgrammingAlgorithm::Buffered3PO: {
				this->set_handler_factory([this](int tid, int fd) {
					const lib::Environment& env = lib::Environment::get();
					return std::make_unique<memprog::Buffered3POProgrammer>(
						-1, tid, fd, env.get_mem_limit_low(), env.get_mem_limit_high(), env.get_mem_limit_max(),
						env.get_batch_size(),
						[this]() {
							this->pause_watching();
						},
						[this]() {
							this->unpause_watching();
						}
					);
				});
				break;
			}
			case lib::ProgrammingAlgorithm::Unrecognized:
			default:
				lib::osprey_fail("unrecognized tracing algorithm");
				break;
			}
		} catch (std::system_error& se) {
			lib::osprey_fail(se.what());
		}
	}

	RecordWatcher::RecordWatcher() : PageFaultWatcher() {
		this->setup_watcher_thread();
		this->watcher_thread = std::thread(std::bind(&RecordWatcher::handle_page_faults, this));
	}

	RecordWatcher::~RecordWatcher() {
		this->exit();
		this->watcher_thread.join();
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

	void RecordWatcher::access_page(
		std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
	) {
		if (source == PageAccessSource::RECORD) {
			this->recorded_accesses.push(page_address);
		} else if (source == PageAccessSource::EBPF) {
			this->faulted_accesses.push_back(page_address);
		}
	}

	void RecordWatcher::handle_page_faults() {
		std::size_t pf_counts = 0;

		std::unique_ptr<AccessHandler>& microset_tracer = this->get_handler(0);
		pftracer::PFTracerWrapper pftracer = pftracer::PFTracerWrapper(
			lib::Environment::get().get_window_size(), lib::content_oblivious_memory_region_base,
			lib::content_oblivious_memory_region_size
		);

		while (!this->exited()) {
			pftracer.poll_rb(100);
			pftracer.consume_rb();
			// if (this->faulted_accesses.size() > window_size * 2) {
			//     std::cerr << "Queue size: " << this->faulted_accesses.size() << std::endl;
			// }

			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			std::uint64_t timestamp = ts.tv_sec * 1000000000 + ts.tv_nsec;

			pf_counts += handle_pending_faults<false>(microset_tracer, timestamp);
			if (microset_tracer->paused()) {
				for (std::pair<std::uint64_t, util::PageAddress>& page_address : this->faulted_accesses) {
					if (!page_address.second.is_nofree_page_address()) {
						microset_tracer->handle_remain_access(page_address.second);
						page_address.second.mark_nofree_page_address();
					}
				}
			}
		}

		pftracer.consume_rb();
		pf_counts += handle_pending_faults<true>(microset_tracer, std::numeric_limits<std::uint64_t>::max() - 1);

		std::cerr << "Total page faults: " << pf_counts << std::endl;
		microset_tracer->finish();
	}

	void RecordWatcher::finish() {
	}

	template <bool force>
	std::size_t RecordWatcher::handle_pending_faults(std::unique_ptr<AccessHandler>& handler, std::uint64_t timestamp) {
		std::size_t address_counts = 0;
		while (true) {
			if (handler->paused()) {
				if constexpr (force) {
					while (handler->paused()) {
						std::this_thread::sleep_for(std::chrono::milliseconds(1));
					}
				} else {
					break;
				}
			}
			std::pair<std::uint64_t, util::PageAddress> ebpf_page_address =
				(this->faulted_accesses.empty())
					? std::make_pair(
						  std::numeric_limits<std::uint64_t>::max(), util::PageAddress::make_empty_page_address()
					  )
					: this->faulted_accesses.front();
			std::pair<std::uint64_t, util::PageAddress> user_page_address =
				(this->recorded_accesses.size() == 0)
					? std::make_pair(
						  std::numeric_limits<std::uint64_t>::max(), util::PageAddress::make_empty_page_address()
					  )
					: this->recorded_accesses.front();

			if (ebpf_page_address.first > timestamp && user_page_address.first > timestamp) {
				break;
			}

			if (ebpf_page_address.first < user_page_address.first) {
				handler->handle_access(ebpf_page_address.second);
				this->faulted_accesses.pop_front();
			} else {
				handler->handle_access(user_page_address.second);
				this->recorded_accesses.pop();
			}

			address_counts += 1;
		}
		return address_counts;
	}

	void RecordWatcher::setup_watcher_thread() {
		try {
			switch (lib::Environment::get().get_tracing_algorithm()) {
			case lib::TracingAlgorithm::Unset:
				return;
			case lib::TracingAlgorithm::Microset:
				this->set_handler_factory([](std::uint32_t tid, int fd) {
					std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<NoOpSinkHandler>();
					std::unique_ptr<AccessHandler> output_handler =
						std::make_unique<OutputAccessHandler>(fd, std::move(no_op_handler));
					return std::make_unique<MicrosetTracer>(
						-1, lib::Environment::get().get_window_size(), std::move(output_handler)
					);
				});
				break;
			case lib::TracingAlgorithm::FIFO:
				this->set_handler_factory([](std::uint32_t tid, int fd) {
					std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<NoOpSinkHandler>();
					std::unique_ptr<AccessHandler> output_handler =
						std::make_unique<OutputAccessHandler>(fd, std::move(no_op_handler));
					return std::make_unique<FIFOTracer>(
						-1, lib::Environment::get().get_window_size(), std::move(output_handler)
					);
				});
				break;
			case lib::TracingAlgorithm::Unrecognized:
			default:
				lib::osprey_fail("unrecognized tracing algorithm");
				break;
			}
		} catch (std::system_error& se) {
			lib::osprey_fail(se.what());
		}
	}

	static std::unique_ptr<PageFaultWatcher> create_watcher() {
		const lib::Environment& env = lib::Environment::get();

		if (env.is_programmed_mode()) {
			return std::make_unique<UFFDWatcher>("Programmer ");
		} else if (env.is_speculative_mode()) {
			return std::make_unique<RecordWatcher>();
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
}
