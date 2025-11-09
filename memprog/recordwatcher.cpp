#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <system_error>
#include <thread>

#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/handler.hpp"
#include "memprog/threadhook.hpp"
#include "memprog/tracer.hpp"
#include "memprog/watcher.hpp"
#include "pftracer/pftracerwrapper.hpp"

namespace osprey::memprog {
	using RecordQueue = util::SPSCQueueFixed<std::pair<std::uint64_t, util::PageAddress>>;
	using FaultQueue = std::deque<std::pair<std::uint64_t, util::PageAddress>>;

	class RecordWatcher : public PageFaultWatcher {
	public:
		RecordWatcher() : PageFaultWatcher() {
			this->setup_watcher_thread();
			this->bootstrap_thread(gettid());
			if (pthread_create_origin(
					&(this->watcher_thread), nullptr, &RecordWatcher::thread_handle_page_faults, this
				) != 0) {
				throw std::system_error(errno, std::generic_category(), "watcher_thread_create");
			}
		}

		virtual ~RecordWatcher() {
			this->exit();
			pthread_join(this->watcher_thread, nullptr);
		}

		void clear_stats() override {
		}

		void bootstrap_thread(std::uint32_t tid) override {
			this->get_handler(tid)->handle_access(util::PageAddress::make_initial_page_address());
		}

		void watch_range(void* address, std::size_t length) override {
			(void) address;
			(void) length;
		}

		void unwatch_range(void* address, std::size_t length) override {
			(void) address;
			(void) length;
		}

		void pause_watching() override {
		}

		void unpause_watching() override {
		}

		void handle_page_faults() override {
			std::size_t pf_counts = 0;

			pftracer::PFTracerWrapper pftracer = pftracer::PFTracerWrapper(
				lib::Environment::get().get_window_size(), lib::content_oblivious_memory_region_base,
				lib::content_oblivious_memory_region_size
			);

			while (!this->exited()) {
				pftracer.poll_rb(100);
				pftracer.consume_rb();

				struct timespec ts;
				clock_gettime(CLOCK_MONOTONIC, &ts);
				std::uint64_t timestamp = ts.tv_sec * 1000000000 + ts.tv_nsec;

				for (std::pair<const std::uint32_t, std::pair<RecordQueue, FaultQueue>>& thread_page_accesses :
					 this->page_accesses) {
					std::unique_ptr<AccessHandler>& microset_tracer = this->get_handler(thread_page_accesses.first);
					pf_counts += handle_pending_faults<false>(microset_tracer, thread_page_accesses.second, timestamp);
					if (microset_tracer->paused()) {
						for (std::pair<std::uint64_t, util::PageAddress>& page_address :
							 thread_page_accesses.second.second) {
							if (!page_address.second.is_nofree_page_address()) {
								microset_tracer->handle_remain_access(page_address.second);
								page_address.second.mark_nofree_page_address();
							}
						}
					}
				}
			}

			std::cerr << "Existed watcher thread, draining remaining page faults..." << std::endl;

			pftracer.consume_rb();
			for (std::pair<const std::uint32_t, std::unique_ptr<AccessHandler>>& microset_tracer : this->handlers_) {
				std::pair<RecordQueue, FaultQueue>& thread_page_accesses = this->page_accesses[microset_tracer.first];
				pf_counts += handle_pending_faults<false>(
					microset_tracer.second, thread_page_accesses, std::numeric_limits<std::uint64_t>::max() - 1
				);
				microset_tracer.second->finish();
			}

			std::cerr << "Total page faults: " << pf_counts << std::endl;
		}

		void finish() override {
		}

		void access_page(
			std::uint32_t tid, std::pair<std::uint64_t, util::PageAddress> page_address, PageAccessSource source
		) override {
			if (source == PageAccessSource::RECORD) {
				this->get_page_accesses(tid).first.push(page_address);
			} else if (source == PageAccessSource::EBPF) {
				this->get_page_accesses(tid).second.push_back(page_address);
			}
		}

	private:
		static void* thread_handle_page_faults(void* arg) {
			static_cast<RecordWatcher*>(arg)->handle_page_faults();
			return nullptr;
		}

		template <bool force>
		std::size_t handle_pending_faults(
			std::unique_ptr<AccessHandler>& handler, std::pair<RecordQueue, FaultQueue>& thread_page_accesses,
			std::uint64_t timestamp
		) {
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
					(thread_page_accesses.second.empty())
						? std::make_pair(
							  std::numeric_limits<std::uint64_t>::max(), util::PageAddress::make_empty_page_address()
						  )
						: thread_page_accesses.second.front();
				std::pair<std::uint64_t, util::PageAddress> user_page_address =
					(thread_page_accesses.first.size() == 0)
						? std::make_pair(
							  std::numeric_limits<std::uint64_t>::max(), util::PageAddress::make_empty_page_address()
						  )
						: thread_page_accesses.first.front();

				if (ebpf_page_address.first > timestamp && user_page_address.first > timestamp) {
					break;
				}

				if (ebpf_page_address.first < user_page_address.first) {
					handler->handle_access(ebpf_page_address.second);
					thread_page_accesses.second.pop_front();
				} else {
					handler->handle_access(user_page_address.second);
					thread_page_accesses.first.pop();
				}

				address_counts += 1;
			}
			return address_counts;
		}

		void setup_watcher_thread() {
			try {
				switch (lib::Environment::get().get_tracing_algorithm()) {
				case lib::TracingAlgorithm::Unset:
					return;
				case lib::TracingAlgorithm::Microset:
					this->set_handler_factory([](std::uint32_t tid) {
						std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<NoOpSinkHandler>();
						std::unique_ptr<AccessHandler> output_handler =
							std::make_unique<OutputAccessHandler>(tid, std::move(no_op_handler));
						return std::make_unique<MicrosetTracer>(
							-1, lib::Environment::get().get_window_size(), std::move(output_handler)
						);
					});
					break;
				case lib::TracingAlgorithm::FIFO:
					this->set_handler_factory([](std::uint32_t tid) {
						std::unique_ptr<AccessHandler> no_op_handler = std::make_unique<NoOpSinkHandler>();
						std::unique_ptr<AccessHandler> output_handler =
							std::make_unique<OutputAccessHandler>(tid, std::move(no_op_handler));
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

		inline std::pair<RecordQueue, FaultQueue>& get_page_accesses(std::uint32_t tid) {
			std::unordered_map<std::uint32_t, std::pair<RecordQueue, FaultQueue>>::iterator it =
				this->page_accesses.find(tid);
			if (it == this->page_accesses.end()) {
				it = this->page_accesses.emplace_hint(
					it, std::piecewise_construct, std::forward_as_tuple(tid), std::forward_as_tuple()
				);
			}
			return it->second;
		}

		std::unordered_map<std::uint32_t, std::pair<RecordQueue, FaultQueue>> page_accesses;
	};

	std::unique_ptr<PageFaultWatcher> create_record_watcher() {
		return std::make_unique<RecordWatcher>();
	}
}
