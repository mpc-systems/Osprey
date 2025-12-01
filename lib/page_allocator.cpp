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

	static inline void wrpkru(uint32_t pkru)
	{
	uint32_t ecx = 0, edx = 0;
	__asm__ volatile (
		"wrpkru\n\t"
		:
		: "a"(pkru), "c"(ecx), "d"(edx)
		: "memory");
	}

	static inline uint32_t rdpkru(void)
	{
		uint32_t eax, edx;
		uint32_t ecx = 0;
		__asm__ volatile (
			"rdpkru\n\t"
			: "=a"(eax), "=d"(edx)
			: "c"(ecx));
		return eax;
	}

class PageAddressAllocator {
	public:
		PageAddressAllocator()
			: tid(gettid()), oid(memprog::getoid(tid)),
			  thread_content_oblivious_memory_region_base(
				  content_oblivious_memory_region_base + (content_oblivious_memory_region_size / max_supported_threads) * oid
			  ),
			  next_page_to_allocate(thread_content_oblivious_memory_region_base) {
			int pkey = memprog::getpkey(tid);
			if (pkey != -1 && pkey != 0) {
				wrpkru(0x3u << (pkey * 2));
				std::cerr << "Thread " << tid << " oid " << oid << " pkey " << pkey << " pkru " << rdpkru()
					<< " content oblivious memory region base " << std::hex << thread_content_oblivious_memory_region_base << std::dec << std::endl;
			}
		}

		inline std::uintptr_t get_thread_content_oblivious_memory_region_base() const {
			return this->thread_content_oblivious_memory_region_base;
		}

		inline std::uintptr_t get_next_page_to_allocate() const {
			return this->next_page_to_allocate;
		}

		inline void add_next_page_to_allocate(std::size_t num_pages) {
			this->next_page_to_allocate += num_pages * page_size;
		}

	private:
		const std::uint32_t tid;
		const std::uint32_t oid;
		const std::uintptr_t thread_content_oblivious_memory_region_base;

		std::uintptr_t next_page_to_allocate;
	};

	static thread_local PageAddressAllocator page_address_allocator;

	class PageAllocator {
	public:
		PageAllocator() = default;

		virtual ~PageAllocator() = default;

		virtual void* allocate_pages(std::size_t num_pages) = 0;

	protected:
		void unmap_region() {
			int rv = munmap(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size
			);
			if (rv != 0) {
				osprey_fail_perror("munmap");
			}
		}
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
			void* rv = reinterpret_cast<void*>(page_address_allocator.get_next_page_to_allocate());

			page_address_allocator.add_next_page_to_allocate(num_pages);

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
			madvise(
				reinterpret_cast<void*>(content_oblivious_memory_region_base), content_oblivious_memory_region_size,
				MADV_NOHUGEPAGE
			);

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
			void* rv = reinterpret_cast<void*>(page_address_allocator.get_next_page_to_allocate());

			page_address_allocator.add_next_page_to_allocate(num_pages);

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
}
