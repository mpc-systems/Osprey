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

#include "lib/page_allocator.hpp"

#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <cassert>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <sstream>
#include <system_error>
#include <thread>

#include "lib/allocator.hpp"
#include "lib/environment.hpp"
#include "lib/page.hpp"
#include "memprog/handler.hpp"
#include "memprog/programmer.hpp"
#include "memprog/tracer.hpp"
#include "memprog/watcher.hpp"
#include "page_allocator.hpp"
#include "util/address.hpp"
#include "util/spscqueue.hpp"

namespace osprey::lib {
	constexpr const char aliased_segment_path[] = "/dev/aliased";
	constexpr const int programmed_mode_core_id = 0;
	constexpr const int speculative_mode_core_id = 1;

	static void check_page_size() {
		/* Sanity-check the page size. */
		long detected_page_size = sysconf(_SC_PAGESIZE);
		if (detected_page_size != page_size) {
			osprey_fail("detected page size is not the expected value");
		}
	}

	class PageAllocator {
	public:
		PageAllocator(std::uint32_t tid) : tid(tid), next_page_to_allocate(content_oblivious_memory_region_base) {
		}

		virtual ~PageAllocator() {
		}

		virtual void* allocate_pages(std::size_t num_pages) = 0;

		void drop_pages(void* ptr, std::size_t num_pages) {
			if (madvise(ptr, num_pages * page_size, MADV_DONTNEED) == -1) {
				osprey_fail_perror("madvise(MADV_DONTNEED)");
			}
		}

		std::uintptr_t get_total_bytes_allocated() const {
			return this->next_page_to_allocate - content_oblivious_memory_region_base;
		}

	protected:
		void unmap_region() {
			int rv = munmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size
			);
			if (rv != 0) {
				osprey_fail_perror("munmap");
			}
		}

		void bind_to_core(int core_id) {
			// cpu_set_t cpuset;
			// CPU_ZERO(&cpuset);
			// CPU_SET(core_id, &cpuset);
			// if (sched_setaffinity(0, sizeof(cpuset), &cpuset) != 0) {
			//     osprey_fail_perror("sched_setaffinity");
			// }
			// return;
		}

		const std::uint32_t tid;

		void* memory_region;
		std::uintptr_t next_page_to_allocate;
	};

	class RegularPageAllocator final : public PageAllocator {
	public:
		RegularPageAllocator(std::uint32_t tid) : PageAllocator(tid) {
			this->bind_to_core(programmed_mode_core_id);
			this->create_anonymous_mapping();
		}

		virtual ~RegularPageAllocator() {
			this->unmap_region();
		}

		void* allocate_pages(std::size_t num_pages) override {
			void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

			this->next_page_to_allocate += num_pages * page_size;

			try {
				memprog::watch_range(rv, num_pages * page_size);
			} catch (std::system_error& se) {
				osprey_fail(se.what());
			}

			return rv;
		}

	private:
		void create_anonymous_mapping() {
			/*
			 * Reserve the entire mapping up front. Guarantees that the
			 * kernel won't use this part of the address space to satisfy
			 * any other allocation.
			 *
			 * We need MAP_SHARED for userfaultfd to work.
			 */
			this->memory_region = mmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size,
				PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0
			);
			if (this->memory_region == MAP_FAILED) {
				osprey_fail_perror("mmap");
			}

			assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);
		}
	};

	class SpeculativePageAllocator final : public PageAllocator {
	public:
		SpeculativePageAllocator(std::uint32_t tid) : PageAllocator(tid) {
			this->bind_to_core(speculative_mode_core_id);
			this->create_anonymous_mapping();
		}

		virtual ~SpeculativePageAllocator() {
			this->unmap_region();

			if (this->aliased_segment_fd != -1 && close(this->aliased_segment_fd) != 0) {
				osprey_fail_perror("close");
			}
		}

		void* allocate_pages(std::size_t num_pages) override {
			void* rv = reinterpret_cast<void*>(this->next_page_to_allocate);

			this->next_page_to_allocate += num_pages * page_size;

			return rv;
		}

	private:
		void create_anonymous_mapping() {
			/*
			 * Reserve the entire mapping up front. Guarantees that the
			 * kernel won't use this part of the address space to satisfy
			 * any other allocation.
			 *
			 * We need MAP_SHARED for userfaultfd to work.
			 */
			this->aliased_segment_fd = open(aliased_segment_path, O_RDWR);
			if (this->aliased_segment_fd == -1) {
				osprey_fail_perror("open");
			}
			this->memory_region = mmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base),
				content_oblivious_memory_region_size + ignored_memory_region_size, PROT_READ | PROT_WRITE,
				MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, this->aliased_segment_fd, 0
			);
			if (this->memory_region == MAP_FAILED) {
				osprey_fail_perror("mmap");
			}

			assert(reinterpret_cast<std::uintptr_t>(this->memory_region) == content_oblivious_memory_region_base);
		}

		int aliased_segment_fd;
	};

	class DefaultPageAllocator : public PageAllocator {
	public:
		DefaultPageAllocator(std::uint32_t tid) : PageAllocator(tid) {
		}

		virtual ~DefaultPageAllocator() {
		}

		void* allocate_pages(std::size_t num_pages) override {
			return mmap(nullptr, num_pages * page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		}
	};

	static std::unique_ptr<PageAllocator> create_page_allocator(std::uint32_t tid) {
		const Environment& env = Environment::get();
		if (env.is_speculative_mode()) {
			return std::make_unique<SpeculativePageAllocator>(tid);
		} else if (env.is_programmed_mode()) {
			return std::make_unique<RegularPageAllocator>(tid);
		} else {
			return std::make_unique<DefaultPageAllocator>(tid);
		}
	}

	static std::unordered_map<std::uint32_t, std::unique_ptr<PageAllocator>> page_allocators;

	void* content_oblivious_page_allocate(std::size_t num_pages) {
		std::uint32_t tid = gettid();
		std::unordered_map<std::uint32_t, std::unique_ptr<PageAllocator>>::iterator it = page_allocators.find(tid);
		if (it == page_allocators.end()) {
			it = page_allocators.insert(it, {tid, create_page_allocator(tid)});
		}
		return it->second->allocate_pages(num_pages);
	}

	void content_oblivious_page_drop(void* ptr, std::size_t num_pages) {
		std::uint32_t tid = gettid();
		std::unordered_map<std::uint32_t, std::unique_ptr<PageAllocator>>::iterator it = page_allocators.find(tid);
		if (it == page_allocators.end()) {
			it = page_allocators.insert(it, {tid, create_page_allocator(tid)});
		}
		it->second->drop_pages(ptr, num_pages);
	}

	void content_oblivious_record_access(std::pair<std::uint64_t, util::PageAddress> page_address) {
		std::uint32_t tid = gettid();
		memprog::access_page(tid, page_address, memprog::PageAccessSource::RECORD);
	}
}
