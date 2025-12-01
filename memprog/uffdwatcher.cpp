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
#include "memprog/threadhook.hpp"
#include "memprog/watcher.hpp"
#include "util/prioritylock.hpp"

namespace osprey::memprog {
	/**
	 * @brief Wraps a userfaultfd file descriptor.
	 *
	 */
	class UFFDWatcher : public PageFaultWatcher {
	public:
		UFFDWatcher(const std::string& label = "")
			: PageFaultWatcher(), fault_fd(syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK)),
			  page_fault_latencies(label + "Page Fault", true), mprot_uffd_latencies(label + "MPROT-UFFD", true),
			  total_uffd_latencies(label + "Total UFFD", true), uffd_lock(std::make_shared<util::PriorityLock>()),
			  shared_swapout_read_page_buffer(std::make_shared<util::FIFOSet<util::PageAddress>>()),
			  shared_swapout_write_page_buffer(std::make_shared<util::FIFOSet<util::PageAddress>>()),
			  shared_swapout_buffer_mutex() {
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
			std::cerr << "Bootstrap thread created" << std::endl;
			this->bootstrap_thread(gettid());
			std::cerr << "Bootstrap thread finished" << std::endl;
			if (pthread_create_origin(
					&(this->watcher_thread), nullptr, &UFFDWatcher::thread_handle_page_faults, this
				) != 0) {
				close(this->fault_fd);
				throw std::system_error(errno, std::generic_category(), "watcher_thread_create");
			}
		}

		virtual ~UFFDWatcher() {
			this->exit();
			pthread_join(this->watcher_thread, nullptr);
			close(this->fault_fd);
		}

		void clear_stats() override {
			this->mprot_uffd_latencies.clear();
			this->total_uffd_latencies.clear();
			this->page_fault_latencies.clear();
			for (std::pair<const std::uint32_t, std::unique_ptr<AccessHandler>>& handler : this->handlers_) {
				handler.second->clear_stats();
			}
		}

		void bootstrap_thread(std::uint32_t tid) override {
			this->get_handler(tid)->bootstrap();
		}

		void watch_range(void* address, std::size_t length) override {
			struct uffdio_register register_info;
			register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
			register_info.range.len = length;
			register_info.mode = UFFDIO_REGISTER_MODE_ACCESS;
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
			for (std::pair<const std::uint32_t, std::unique_ptr<AccessHandler>>& handler : this->handlers_) {
				handler.second->finish();
			}
		}

		void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) override {
		}

	private:
		static void* thread_handle_page_faults(void* arg) {
			static_cast<UFFDWatcher*>(arg)->handle_page_faults();
			return nullptr;
		}

		bool handle_pending_faults() {
			this->total_uffd_latencies.start_event();

			struct uffd_msg msgs[8];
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
				p->async_handle_access_with_callback(page_address, [this, msg]() {
					if ((msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_ACCESS) != 0) {
						struct uffdio_mprot mprot_info;
						mprot_info.range.start = util::PageAddress::mask_page_address(msg.arg.pagefault.address);
						mprot_info.range.len = osprey::lib::page_size;
						mprot_info.prot = PROT_READ | PROT_WRITE;
						mprot_info.pkey = 0;

						this->mprot_uffd_latencies.start_event();
						if (ioctl(this->fault_fd, UFFDIO_MPROT, &mprot_info) == -1) {
							if (errno == ESRCH) {
								/* Process exited. */
								return true;
							} else {
								// std::cerr << "ioctl(UFFDIO_MPROT) failed: " << std::strerror(errno) << std::endl;
								throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_MPROT)");
							}
						}
						this->mprot_uffd_latencies.finish_event();
					}
				});
				this->page_fault_latencies.finish_event();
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
						env.get_batch_size(), this->uffd_lock, this->shared_swapout_read_page_buffer,
						this->shared_swapout_write_page_buffer, this->shared_swapout_buffer_mutex,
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
		util::DisjointLatencyStreamStats mprot_uffd_latencies;

		std::shared_ptr<util::PriorityLock> uffd_lock;

		std::shared_ptr<util::FIFOSet<util::PageAddress>> shared_swapout_read_page_buffer;
		std::shared_ptr<util::FIFOSet<util::PageAddress>> shared_swapout_write_page_buffer;
		std::mutex shared_swapout_buffer_mutex;
	};

	std::unique_ptr<PageFaultWatcher> create_uffd_watcher() {
		return std::make_unique<UFFDWatcher>();
	}
}
