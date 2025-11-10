#include "lib/page_allocator.hpp"
#include "memprog/watcher.hpp"
#include "util/address.hpp"

namespace osprey::lib {
	class Recorder {
	public:
		Recorder() : tid(static_cast<std::uint32_t>(gettid())) {
		}

		~Recorder() {
			std::cerr << "Recorder for thread " << this->tid << " destroyed" << std::endl;
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			std::uint64_t timestamp = ts.tv_sec * 1000000000 + ts.tv_nsec;
			this->access_page(std::make_pair(
				timestamp, util::PageAddress::make_exiting_page_address()
			));
		}

		void access_page(std::pair<std::uint64_t, util::PageAddress> page_access) {
			memprog::access_page(this->tid, page_access, memprog::PageAccessSource::RECORD);
		}

	private:
		std::uint32_t tid;
	};

	static thread_local Recorder recorder;

	void content_oblivious_record_access(std::pair<std::uint64_t, util::PageAddress> page_access) {
		if ((static_cast<uintptr_t>(page_access.second) < content_oblivious_memory_region_base) ||
			(static_cast<uintptr_t>(page_access.second) >
			 content_oblivious_memory_region_base + content_oblivious_memory_region_size)) {
			return;
		}
		recorder.access_page(page_access);
	}
}
