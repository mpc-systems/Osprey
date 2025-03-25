#include <linux/userfaultfd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <system_error>
#include <thread>

#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/handler.hpp"
#include "memprog/programmer.hpp"
#include "memprog/watcher.hpp"

namespace osprey::memprog {
	/**
	 * @brief Wraps a userfaultfd file descriptor.
	 *
	 */
	class UFFDWatcher : public PageFaultWatcher {
	public:
		UFFDWatcher(const std::string& label = "")
			: PageFaultWatcher(), fault_fd(syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK)),
			  page_fault_latencies(label + "Page Fault", true), continue_uffd_latencies(label + "Continue-UFFD", true),
			  zeropage_uffd_latencies(label + "ZeroPage-UFFD", true), total_uffd_latencies(label + "Total UFFD", true) {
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

		virtual ~UFFDWatcher() {
			this->exit();
			this->watcher_thread.join();
			close(this->fault_fd);
		}

		void watch_range(void* address, std::size_t length) override {
			struct uffdio_register register_info;
			register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
			register_info.range.len = length;
			register_info.mode = UFFDIO_REGISTER_MODE_MISSING | UFFDIO_REGISTER_MODE_MINOR;
			if (ioctl(this->fault_fd, UFFDIO_REGISTER, &register_info) != 0) {
				throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_REGISTER)");
			}
		}

		void unwatch_range(void* address, std::size_t length) override {
			struct uffdio_range range_info;
			range_info.start = reinterpret_cast<std::uintptr_t>(address);
			range_info.len = length;
			if (ioctl(this->fault_fd, UFFDIO_UNREGISTER, &range_info) != 0) {
				throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNREGISTER)");
			}
		}

		void pause_watching() override {
			if (ioctl(this->fault_fd, UFFDIO_PAUSE, nullptr) != 0) {
				throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_PAUSE)");
			}
		}

		void unpause_watching() override {
			if (ioctl(this->fault_fd, UFFDIO_UNPAUSE, nullptr) != 0) {
				throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNPAUSE)");
			}
		}

		void handle_page_faults() override {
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

		void finish() override {
		}

		void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) override {
		}

	private:
		bool handle_pending_faults(std::size_t batch_size = 8) {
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

			for (std::size_t i = 0; i < read_size / sizeof(msgs[0]); i++) {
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
				Buffered3POProgrammer* p = dynamic_cast<Buffered3POProgrammer*>(this->get_handler(ptid).get());
				p->handle_access(page_address);
				this->page_fault_latencies.finish_event();

				bool all_unmapped;
				do {
					all_unmapped = true;
					for (std::pair<const std::uint32_t, std::unique_ptr<AccessHandler>>& handler : this->handlers_) {
						Buffered3POProgrammer* programmer = dynamic_cast<Buffered3POProgrammer*>(handler.second.get());
						util::PageAddress prog_key_page_address = programmer->get_key_page_address();
						programmer->clean_pages(prog_key_page_address, lib::page_size);
						mprotect(
							reinterpret_cast<void*>(static_cast<std::uintptr_t>(prog_key_page_address)), lib::page_size,
							PROT_NONE
						);
						mprotect(
							reinterpret_cast<void*>(static_cast<std::uintptr_t>(prog_key_page_address)), lib::page_size,
							PROT_READ | PROT_WRITE
						);
						if ((programmer->is_mapped(prog_key_page_address, lib::page_size)[0] & 1) ||
							prog_key_page_address == page_address) {
							std::cerr << "Key page address is still mapped: 0x" << std::hex << prog_key_page_address
									  << std::dec << std::endl;
							programmer->handle_access(prog_key_page_address);
							all_unmapped = false;
						}
					}
				} while (!all_unmapped);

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
							// std::cerr << "ioctl(UFFDIO_CONTINUE) failed: " << std::strerror(errno) << std::endl;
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
							// std::cerr << "ioctl(UFFDIO_ZEROPAGE) failed: " << std::strerror(errno) << std::endl;
							throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_ZEROPAGE)");
						}
					}
					this->zeropage_uffd_latencies.finish_event();
				}
			}

			this->total_uffd_latencies.finish_event();

			return false;
		}

		void setup_watcher_thread() {
			switch (lib::Environment::get().get_programming_algorithm()) {
			case lib::ProgrammingAlgorithm::Unset:
				return;
			case lib::ProgrammingAlgorithm::WatchOnly: {
				this->set_handler_factory([](std::uint32_t) {
					return std::make_unique<memprog::NoOpSinkHandler>();
				});
				break;
			}
			case lib::ProgrammingAlgorithm::WatchDebug: {
				this->set_handler_factory([](std::uint32_t) {
					std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<memprog::NoOpSinkHandler>();
					return std::make_unique<memprog::DebugAccessHandler>("Page Fault", std::move(no_op_handler));
				});
				break;
			}
			case lib::ProgrammingAlgorithm::Buffered3PO: {
				this->set_handler_factory([this](std::uint32_t tid) {
					const lib::Environment& env = lib::Environment::get();
					return std::make_unique<memprog::Buffered3POProgrammer>(
						-1, tid, env.get_mem_limit_low(), env.get_mem_limit_high(), env.get_mem_limit_max(),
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
		}

		const int fault_fd;

		util::DisjointLatencyStreamStats page_fault_latencies;
		util::DisjointLatencyStreamStats total_uffd_latencies;
		util::DisjointLatencyStreamStats continue_uffd_latencies;
		util::DisjointLatencyStreamStats zeropage_uffd_latencies;
	};

	std::unique_ptr<PageFaultWatcher> create_uffd_watcher() {
		return std::make_unique<UFFDWatcher>();
	}
}
