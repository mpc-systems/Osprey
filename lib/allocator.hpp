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

#ifndef OSPREY_LIB_ALLOCATOR_HPP_
#define OSPREY_LIB_ALLOCATOR_HPP_

#include <boost/dynamic_bitset.hpp>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory_resource>
#include <queue>
#include <unordered_map>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "lib/priority_queue.hpp"

namespace osprey::lib {
	using ObjectSize = std::size_t;
	using FreeSlotCount = std::uint64_t;
	using SlabPageAddress = std::uintptr_t;
	using PagePointer = void*;

	static constexpr bool const slab_allocator_debug = false;
	constexpr const std::uint64_t min_objects_per_slab = UINT64_C(8);
	constexpr const std::uint64_t min_pages_per_slab = UINT64_C(512);

	struct Slab {
		SlabPageAddress pages;
		boost::dynamic_bitset<> available_slots;
		ObjectSize object_size;
		std::uint64_t num_pages;

		Slab(SlabPageAddress pages, FreeSlotCount free_slot_count, ObjectSize object_size, std::uint64_t num_pages)
			: pages(pages), available_slots(free_slot_count), object_size(object_size), num_pages(num_pages) {
			available_slots.flip();
		}
	};

	struct FreeSlabsStore {
		PriorityQueue<FreeSlotCount, SlabPageAddress> available_slabs;
	};

	struct AllocatorStats {
		std::uint64_t num_slab_stores;
		std::uint64_t num_slabs;
		std::uint64_t slab_store_metadata_size;
		std::uint64_t slab_metadata_size;
		std::uint64_t num_slab_pages_allocated;
		std::uint64_t num_slab_bytes_allocated;
		std::uint64_t actual_bytes_needed;

		std::uint64_t total_bytes_used() {
			return slab_store_metadata_size + slab_metadata_size + num_slab_bytes_allocated;
		};

		double memory_efficiency() {
			return static_cast<double>(this->total_bytes_used()) / actual_bytes_needed;
		};
	};

	class BaseAllocator {
	public:
		BaseAllocator() : tid(static_cast<std::uint32_t>(gettid())) {
		}

		virtual void* allocate_object(ObjectSize object_size) = 0;
		virtual void free_object(void* ptr) = 0;
		virtual ObjectSize get_object_size(void* ptr) = 0;
		virtual void get_allocator_statistics(AllocatorStats& stats) = 0;
		virtual ~BaseAllocator() = default;

	protected:
		const std::uint32_t tid;
	};

	class SlabAllocator : public BaseAllocator {
	public:
		SlabAllocator() : BaseAllocator(), actual_bytes_needed(0), num_slab_pages_allocated(0) {
		}

		void* allocate_object(ObjectSize object_size) override;
		void free_object(void* ptr) override;
		ObjectSize get_object_size(void* ptr) override;

		/* Statistics */
		void get_allocator_statistics(AllocatorStats& stats) override;

	private:
		std::unordered_map<ObjectSize, FreeSlabsStore> slabs_store;
		std::array<Slab*, (content_oblivious_memory_region_size / page_size) / min_pages_per_slab> slabs_mapping = {
			nullptr};

		/* Statistics */
		std::uint64_t actual_bytes_needed;
		std::uint64_t num_slab_pages_allocated;
	};

	/**
	 * @brief Allocates memory in a region of the virtual address space
	 * dedicated for content-oblivious data.
	 *
	 * @param size The number of bytes to allocate.
	 * @return A pointer to the allocated space, or nullptr on failure.
	 */
	void* content_oblivious_malloc(std::size_t size);

	/**
	 * @brief Frees space allocated with `content_oblivious_malloc`.
	 *
	 * @param ptr A pointer to the allocated space to free.
	 */
	void content_oblivious_free(void* ptr);

	/**
	 * @brief Allocates space in a region of the virtual address space
	 * dedicated for content-oblivious data, and clears the memory if the
	 * allocator is configured to maintain its contents.
	 *
	 * @param num_members Number of elements for which to allocate space.
	 * @param size The size of each element.
	 * @return A pointer to the allocated space, or nullptr on failure.
	 */
	void* content_oblivious_calloc(std::size_t num_members, std::size_t size);

	/**
	 * @brief Changes the size of an allocation from the content-oblivious
	 * region of the virtual address space.
	 *
	 * @param ptr A pointer to the allocated space to resize.
	 * @param size The desired size of the allocated space.
	 * @return A pointer to the resized allocation, or nullptr on failure.
	 */
	void* content_oblivious_realloc(void* ptr, std::size_t size);

	bool content_oblivious_enabeled();

	bool content_oblivious_is_speculative();

	/**
	 * @brief Provides memory efficiency statistics for the allocator.
	 *
	 * @param stats An AllocatorStats object.
	 */
	void get_allocator_stats(osprey::lib::AllocatorStats& stats);

	template <typename T>
	class ContentObliviousAllocator : public std::allocator<T> {
	public:
		using value_type = T;
		using pointer = T*;

		pointer allocate(std::size_t n) {
			return reinterpret_cast<pointer>(content_oblivious_malloc(n * sizeof(T)));
		}

		void deallocate(pointer p, std::size_t n __attribute__((unused))) {
			content_oblivious_free(p);
		}

		template <typename U>
		struct rebind {
			using other = ContentObliviousAllocator<U>;
		};
	};

	template <typename T, typename U>
	bool operator==(const ContentObliviousAllocator<T>&, const ContentObliviousAllocator<U>&) {
		return true;
	}

	template <typename T, typename U>
	bool operator!=(const ContentObliviousAllocator<T>&, const ContentObliviousAllocator<U>&) {
		return false;
	}

	struct ContentObliviousMemoryResource : std::pmr::memory_resource {
	protected:
		void* do_allocate(size_t bytes, size_t alignment) override {
			(void) alignment;
			return reinterpret_cast<void*>(content_oblivious_malloc(bytes));
		}

		void do_deallocate(void* p, size_t bytes, size_t alignment) override {
			(void) alignment;
			(void) bytes;
			content_oblivious_free(p);
		}

		bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
			return this == &other;
		}
	};

	std::pmr::memory_resource* get_content_oblivious_memory_resource();
}

#endif
