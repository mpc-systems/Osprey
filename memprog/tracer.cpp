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

#include "memprog/tracer.hpp"

#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <queue>
#include <system_error>
#include <vector>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/handler.hpp"

namespace osprey::memprog {
	void merge_pages(const std::set<util::PageAddress>& pages, std::vector<struct iovec>& iovecs) {
		assert(iovecs.empty());
		if (pages.empty()) {
			return;
		}

		std::set<util::PageAddress>::const_iterator pages_it = pages.begin();
		iovecs.push_back({reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size});
		++pages_it;

		for (; pages_it != pages.end(); ++pages_it) {
			struct iovec& iov = iovecs.back();
			if (reinterpret_cast<std::uintptr_t>(iov.iov_base) + iov.iov_len ==
				static_cast<std::uintptr_t>(*pages_it)) {
				iov.iov_len += lib::page_size;
			} else {
				iovecs.push_back({reinterpret_cast<void*>(static_cast<std::uintptr_t>(*(pages_it))), lib::page_size});
			}
		}
	}


	MicrosetTracer::MicrosetTracer(
		int target_process_fd, std::size_t window_size, std::unique_ptr<AccessHandler> next_handler
	)
		: target_fd(target_process_fd), max_microset_size(window_size), next(std::move(next_handler)) {
		assert(window_size != 0);
	}

	void MicrosetTracer::handle_access(util::PageAddress page_address) {
		assert(this->current_microset.size() <= this->max_microset_size);
		if (this->current_microset.size() == this->max_microset_size) {
			this->drain_microset();
		}

		if (page_address.is_invalid_page_address()) {
			return;
		}

		if (this->current_microset.insert(static_cast<std::uintptr_t>(page_address)).second) {
			this->next->handle_access(page_address);
		}
	}

	void MicrosetTracer::finish() {
		/*
		 * Don't drain the microset here; process_madvise yields ESRCH if the process has
		 * exited, even if it has not been waited on.
		 */
		this->next->finish();
	}

	bool MicrosetTracer::paused() {
		return this->next->paused();
	}

	void MicrosetTracer::handle_remain_access(util::PageAddress page_address) {
		if (this->current_microset.size() >= this->max_microset_size / 16) {
			this->drain_microset();
		}
		this->current_microset.insert(static_cast<std::uintptr_t>(page_address));
	}

	void MicrosetTracer::set_window_size(std::size_t window_size) {
		if (this->current_microset.size() > window_size) {
			this->drain_microset();
		}
		this->max_microset_size = window_size;
	}

	void MicrosetTracer::drain_microset() {
		if (this->current_microset.size() != 0) {
			if (this->target_fd == -1) {
				std::vector<struct iovec> ioves;
				merge_pages(this->current_microset, ioves);
				for (struct iovec& iov : ioves) {
					// std::cerr << "madvise(0x" << std::hex << reinterpret_cast<uint64_t>(iov.iov_base) << ", "
					//           << iov.iov_len << ", MADV_DONTNEED)" << std::dec << std::endl;
					if (madvise(iov.iov_base, iov.iov_len, MADV_DONTNEED) == -1) {
						throw std::system_error(errno, std::generic_category(), "madvise(MADV_DONTNEED)");
					}
				}
			}
			this->current_microset.clear();
		}
	}

	FIFOTracer::FIFOTracer(int target_process_fd, std::size_t window_size, std::unique_ptr<AccessHandler> next_handler)
		: target_fd(target_process_fd), max_window_size(window_size), next(std::move(next_handler)) {
		assert(window_size != 0);
	}

	void FIFOTracer::handle_access(util::PageAddress page_address) {
		assert(this->current_window.size() <= this->max_window_size);

		if (page_address.is_invalid_page_address()) {
			return;
		}

		if (this->current_window.size() == this->max_window_size) {
			this->remove_access_from_window(static_cast<std::uintptr_t>(this->current_window.front()));
			this->current_window.pop();
		}

		this->current_window.push(page_address);
		this->next->handle_access(page_address);
	}

	void FIFOTracer::finish() {
		this->next->finish();
	}

	void FIFOTracer::set_window_size(std::size_t window_size) {
		while (this->current_window.size() > window_size) {
			this->remove_access_from_window(static_cast<std::uintptr_t>(this->current_window.front()));
			this->current_window.pop();
		}
		this->max_window_size = window_size;
	}

	void FIFOTracer::remove_access_from_window(std::uintptr_t page_address) {
		if (this->target_fd == -1) {
			if (madvise(reinterpret_cast<void*>(page_address), lib::page_size, MADV_DONTNEED) == -1) {
				throw std::system_error(errno, std::generic_category(), "madvise(MADV_DONTNEED)");
			}
		} else {
			struct iovec iov;
			iov.iov_base = reinterpret_cast<void*>(page_address);
			iov.iov_len = lib::page_size;

			ssize_t rv = syscall(SYS_process_madvise, this->target_fd, &iov, 1, MADV_DONTNEED, 0);
			if (rv == -1) {
				throw std::system_error(errno, std::generic_category(), "syscall(SYS_process_madvise)");
			}
			assert(rv == lib::page_size);
		}
	}
}
