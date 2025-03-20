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

#include "lib/allocator.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <memory>

#include "lib/environment.hpp"
#include "lib/page_allocator.hpp"

namespace osprey::lib {
	void* SlabAllocator::allocate_object(ObjectSize object_size) {
		if (object_size <= 0) {
			return nullptr;
		}

		this->actual_bytes_needed += object_size;

		std::uint64_t num_pages =
			std::max(((object_size * min_objects_per_slab) + page_size - 1) / page_size, min_pages_per_slab);
		num_pages = ((num_pages + min_pages_per_slab - 1) / min_pages_per_slab) * min_pages_per_slab;
		FreeSlabsStore& slab_store = this->slabs_store[object_size];

		FreeSlotCount free_slot_count;
		Slab* slab;
		if (slab_store.available_slabs.empty()) {
			void* pages = content_oblivious_page_allocate(num_pages);
			this->num_slab_pages_allocated += num_pages;
			SlabPageAddress base_page_addr = reinterpret_cast<std::uintptr_t>(pages);
			free_slot_count = (page_size * num_pages) / object_size;
			Slab* new_slab = new Slab{base_page_addr, free_slot_count, object_size, num_pages};
			slab = new_slab;
			for (std::uintptr_t addr = base_page_addr; addr < base_page_addr + (page_size * num_pages);
				 addr += page_size * min_pages_per_slab) {
				this->slabs_mapping[(addr - content_oblivious_memory_region_base) / (page_size * min_pages_per_slab)] =
					slab;
			}
			slab_store.available_slabs.insert(free_slot_count, slab->pages);
		} else {
			const std::pair<FreeSlotCount, SlabPageAddress>& fullest_slab = slab_store.available_slabs.min();
			free_slot_count = fullest_slab.first;
			slab =
				this->slabs_mapping
					[(fullest_slab.second - content_oblivious_memory_region_base) / (page_size * min_pages_per_slab)];
		}

		if constexpr (slab_allocator_debug) {
			std::cout << "[ALLOCATOR_DEBUG] Free slot count before is: " << free_slot_count << std::endl;
		}

		boost::dynamic_bitset<>::size_type next_available_idx = slab->available_slots.find_first();
		assert(next_available_idx != boost::dynamic_bitset<>::npos);
		void* ptr = reinterpret_cast<void*>(slab->pages + (next_available_idx * object_size));
		slab->available_slots.flip(next_available_idx);

		if (free_slot_count == 1) {
			slab_store.available_slabs.remove_min();
		} else {
			slab_store.available_slabs.decrease_key(free_slot_count - 1, slab->pages);
		}

		return ptr;
	}

	void SlabAllocator::free_object(void* ptr) {
		SlabPageAddress ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);

		ObjectSize object_size;

		Slab* slab =
			this->slabs_mapping[(ptr_addr - content_oblivious_memory_region_base) / (page_size * min_pages_per_slab)];
		if (slab == nullptr) {
			return;
		}
		object_size = slab->object_size;
		if (ptr_addr < slab->pages || ptr_addr > (slab->pages + (page_size * slab->num_pages))) {
			osprey::lib::osprey_fail("Address does not correspond to an allocation");
		}
		FreeSlabsStore& slab_store = this->slabs_store[object_size];
		if (slab->available_slots.none()) {
			slab_store.available_slabs.insert(1, slab->pages);
		} else {
			FreeSlotCount free_slot_count = slab_store.available_slabs.get_key(slab->pages);
			slab_store.available_slabs.increase_key(free_slot_count + 1, slab->pages);
		}
		slab->available_slots.flip((ptr_addr - slab->pages) / object_size);
		this->actual_bytes_needed -= object_size;
	}

	ObjectSize SlabAllocator::get_object_size(void* ptr) {
		SlabPageAddress ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);

		ObjectSize object_size;

		Slab* slab =
			this->slabs_mapping[(ptr_addr - content_oblivious_memory_region_base) / (page_size * min_pages_per_slab)];
		if (!(ptr_addr < slab->pages || ptr_addr > (slab->pages + (page_size * slab->num_pages)))) {
			return slab->object_size;
		}
		// TODO: return the right value in this case
		return 0;
	}

	void SlabAllocator::get_allocator_statistics(AllocatorStats& stats) {
		stats.num_slab_stores = this->slabs_store.size();
		stats.num_slabs = 0;
		stats.slab_store_metadata_size = this->slabs_store.size() * sizeof(FreeSlabsStore);
		stats.slab_metadata_size = 0;
		stats.num_slab_pages_allocated = this->num_slab_pages_allocated;
		stats.num_slab_bytes_allocated = this->num_slab_pages_allocated * page_size;
		stats.actual_bytes_needed = this->actual_bytes_needed;
	}

	class DefaultAllocator : public BaseAllocator {
	public:
		DefaultAllocator(std::uint32_t tid) : BaseAllocator(tid) {
		}

		void* allocate_object(ObjectSize object_size) override {
			return std::malloc(object_size);
		}

		void free_object(void* ptr) override {
			std::free(ptr);
		}

		virtual ObjectSize get_object_size(void* ptr) override {
			return 0;
		}

		virtual void get_allocator_statistics(AllocatorStats& stats) override {
			return;
		}
	};

	std::unique_ptr<BaseAllocator> create_allocator(std::uint32_t tid) {
		if (Environment::get().is_speculative_mode() || Environment::get().is_programmed_mode()) {
			return std::make_unique<SlabAllocator>(tid);
		} else {
			return std::make_unique<DefaultAllocator>(tid);
		}
	}

	static std::unordered_map<std::uint32_t, std::unique_ptr<BaseAllocator>> allocators;

	void* content_oblivious_malloc(std::size_t size) {
		std::uint32_t tid = gettid();
		std::unordered_map<std::uint32_t, std::unique_ptr<BaseAllocator>>::iterator it = allocators.find(tid);
		if (it == allocators.end()) {
			it = allocators.insert(it, {tid, create_allocator(tid)});
		}
		return it->second->allocate_object(size);
	}

	void content_oblivious_free(void* ptr) {
		std::uint32_t tid = gettid();
		std::unordered_map<std::uint32_t, std::unique_ptr<BaseAllocator>>::iterator it = allocators.find(tid);
		if (it == allocators.end()) {
			it = allocators.insert(it, {tid, create_allocator(tid)});
		}
		it->second->free_object(ptr);
	}

	void* content_oblivious_calloc(std::size_t num_members, std::size_t size) {
		std::size_t overall_size;
		if (__builtin_umull_overflow(num_members, size, &overall_size)) {
			return nullptr;
		}
		void* allocated_objects = content_oblivious_malloc(overall_size);
		if (allocated_objects == nullptr) {
			return nullptr;
		}
		std::memset(allocated_objects, 0x00, overall_size);
		return allocated_objects;
	}

	void* content_oblivious_realloc(void* ptr, std::size_t size) {
		if (ptr == nullptr) {
			return content_oblivious_malloc(size);
		} else if (size == 0) {
			content_oblivious_free(ptr);
			return nullptr;
		} else {
			std::uint32_t tid = gettid();
			std::unordered_map<std::uint32_t, std::unique_ptr<BaseAllocator>>::iterator it = allocators.find(tid);
			if (it == allocators.end()) {
				it = allocators.insert(it, {tid, create_allocator(tid)});
			}
			std::size_t old_size = it->second->get_object_size(ptr);
			if (size == old_size) {
				return ptr;
			}
			void* new_allocation = content_oblivious_malloc(size);
			if (new_allocation == nullptr) {
				return nullptr;
			}
			std::memcpy(new_allocation, ptr, std::min(old_size, size));
			content_oblivious_free(ptr);
			return new_allocation;
		}
	}

	bool content_oblivious_enabeled() {
		return Environment::get().is_speculative_mode() || Environment::get().is_programmed_mode();
	}

	bool content_oblivious_is_speculative() {
		return Environment::get().is_speculative_mode();
	}

	void get_allocator_stats(osprey::lib::AllocatorStats& stats) {
		std::uint32_t tid = gettid();
		std::unordered_map<std::uint32_t, std::unique_ptr<BaseAllocator>>::iterator it = allocators.find(tid);
		if (it == allocators.end()) {
			it = allocators.insert(it, {tid, create_allocator(tid)});
		}
		it->second->get_allocator_statistics(stats);
	}
}
