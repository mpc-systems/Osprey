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

	class PageAllocator {
	public:
		PageAllocator() : next_page_to_allocate(content_oblivious_memory_region_base) {
		}

		virtual ~PageAllocator() {
		}

		virtual void* allocate_pages(std::size_t num_pages) = 0;

		static void drop_pages(void* ptr, std::size_t num_pages) {
			if (madvise(ptr, num_pages * page_size, MADV_DONTNEED) == -1) {
				osprey_fail_perror("madvise(MADV_DONTNEED)");
			}
		}

		std::uintptr_t get_total_bytes_allocated() const {
			return this->next_page_to_allocate.load() - content_oblivious_memory_region_base;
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

		std::atomic<std::uintptr_t> next_page_to_allocate;
	};

	class RegularPageAllocator final : public PageAllocator {
	public:
		RegularPageAllocator() : PageAllocator() {
			this->create_anonymous_mapping();
		}

		virtual ~RegularPageAllocator() {
			this->unmap_region();
		}

		void* allocate_pages(std::size_t num_pages) override {
			void* rv = reinterpret_cast<void*>(this->next_page_to_allocate.load());

			this->next_page_to_allocate.fetch_add(num_pages * page_size);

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
			void* rv = mmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size,
				PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0
			);
			if (rv == MAP_FAILED) {
				osprey_fail_perror("mmap");
			}

			assert(reinterpret_cast<std::uintptr_t>(rv) == content_oblivious_memory_region_base);
		}
	};

	class SpeculativePageAllocator final : public PageAllocator {
	public:
		SpeculativePageAllocator() : PageAllocator(), aliased_segment_fd(open(aliased_segment_path, O_RDWR)) {
			this->create_anonymous_mapping();
		}

		virtual ~SpeculativePageAllocator() {
			this->unmap_region();

			if (this->aliased_segment_fd != -1 && close(this->aliased_segment_fd) != 0) {
				osprey_fail_perror("close");
			}
		}

		void* allocate_pages(std::size_t num_pages) override {
			void* rv = reinterpret_cast<void*>(this->next_page_to_allocate.load());

			this->next_page_to_allocate.fetch_add(num_pages * page_size);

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
			if (this->aliased_segment_fd == -1) {
				osprey_fail_perror("open");
			}
			void* rv = mmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size,
				PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, this->aliased_segment_fd, 0
			);
			if (rv == MAP_FAILED) {
				osprey_fail_perror("mmap");
			}

			assert(reinterpret_cast<std::uintptr_t>(rv) == content_oblivious_memory_region_base);
		}

		const int aliased_segment_fd;
	};

	class DefaultPageAllocator : public PageAllocator {
	public:
		DefaultPageAllocator() : PageAllocator() {
		}

		virtual ~DefaultPageAllocator() {
		}

		void* allocate_pages(std::size_t num_pages) override {
			return mmap(nullptr, num_pages * page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		}
	};

	static std::unique_ptr<PageAllocator> create_page_allocator() {
		const Environment& env = Environment::get();
		if (env.is_speculative_mode()) {
			return std::make_unique<SpeculativePageAllocator>();
		} else if (env.is_programmed_mode()) {
			return std::make_unique<RegularPageAllocator>();
		} else {
			return std::make_unique<DefaultPageAllocator>();
		}
	}

	static std::unique_ptr<PageAllocator> page_allocator = create_page_allocator();

	void* content_oblivious_page_allocate(std::size_t num_pages) {
		return page_allocator->allocate_pages(num_pages);
	}

	void content_oblivious_page_drop(void* ptr, std::size_t num_pages) {
		PageAllocator::drop_pages(ptr, num_pages);
	}

	void content_oblivious_record_access(std::pair<std::uint64_t, util::PageAddress> page_address) {
		std::uint32_t tid = gettid();
		if (static_cast<uintptr_t>(page_address.second) < lib::content_oblivious_memory_region_base ||
			static_cast<uintptr_t>(page_address.second) >
				lib::content_oblivious_memory_region_base + lib::content_oblivious_memory_region_size) {
			return;
		}
		memprog::access_page(tid, page_address, memprog::PageAccessSource::RECORD);
	}
}
