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
        virtual void* allocate_object(ObjectSize object_size) = 0;
        virtual void free_object(void* ptr) = 0;
        virtual ObjectSize get_object_size(void* ptr) = 0;
        virtual void get_allocator_statistics(AllocatorStats& stats) = 0;
        virtual ~BaseAllocator() = default;
    };

    class SlabAllocator : public BaseAllocator {
    public:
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

    void content_oblivious_address_range(struct iovec* iov);

    template <std::size_t unit>
    class MemoryAllocator {
    public:
        void* allocate(std::size_t size) {
            std::size_t aligned_size = MemoryAllocator::nextPowerOf2(size);
            if (aligned_size > page_size) {
                return content_oblivious_page_allocate((size + page_size - 1) >> page_shift);
            }
            return reinterpret_cast<void*>(
                find_slot(this->free_lists[MemoryAllocator::getPowerOf2(aligned_size) - MemoryAllocator::unit_power],
                          aligned_size));
        }

        void deallocate(void* p, std::size_t size) {
            std::size_t aligned_size = MemoryAllocator::nextPowerOf2(size);
            if (aligned_size > page_size) {
                content_oblivious_page_drop(p, (size + page_size - 1) >> page_shift);
            } else {
                this->free_lists[MemoryAllocator::getPowerOf2(aligned_size) - MemoryAllocator::unit_power].push(
                    reinterpret_cast<std::uintptr_t>(p));
            }
        }

    private:
        std::uintptr_t find_slot(std::queue<std::uintptr_t>& free_list, std::size_t size) {
            if (free_list.empty()) {
                std::uintptr_t page = reinterpret_cast<std::uintptr_t>(content_oblivious_page_allocate(1));
                for (std::uintptr_t p = page; p < page + page_size; p += size) {
                    free_list.push(p);
                }
            }

            std::uintptr_t slot = free_list.front();
            free_list.pop();
            return slot;
        }

        static inline std::size_t nextPowerOf2(std::size_t x) {
            if (x == 0)
                return unit;
            x = (x + unit - 1) & ~(unit - 1);
            x--;
            x |= x >> 1;
            x |= x >> 2;
            x |= x >> 4;
            x |= x >> 8;
            x |= x >> 16;
#if defined(__SIZEOF_SIZE_T__) && __SIZEOF_SIZE_T__ == 8
            x |= x >> 32; // Additional step for 64-bit architectures
#endif
            return x + 1;
        }

        static inline std::size_t getPowerOf2(std::size_t x) {
#if defined(__GNUC__) || defined(__clang__)
            return __builtin_ctzll(x); // Fastest way (O(1) using CPU instruction)
#elif defined(_MSC_VER)
            unsigned long index;
            _BitScanForward64(&index, x);
            return index;
#else
            std::size_t power = 0;
            while (x > 1) {
                x >>= 1;
                power++;
            }
            return power;
#endif
        }

        static constexpr std::size_t get_slot_num() {
            static_assert((page_size / unit) * unit == page_size, "unit must be a divisor of page_size");
            return page_size / unit;
        }

        template <std::size_t N, std::size_t power = 0>
        struct GetPowerOf2 : GetPowerOf2<(N >> 1), power + 1> {};

        template <std::size_t power>
        struct GetPowerOf2<1, power> {
            static constexpr std::size_t value = power;
        };

        static constexpr std::size_t unit_power = GetPowerOf2<unit>::value;

        std::array<std::queue<std::uintptr_t>, get_slot_num()> free_lists;
    };

    template <typename T>
    class ContentObliviousAllocator : public std::allocator<T> {
    public:
        using value_type = T;
        using pointer = T*;

        pointer allocate(std::size_t n) {
            // return reinterpret_cast<pointer>(memory_allocator.allocate(n * sizeof(T)));
            return reinterpret_cast<pointer>(content_oblivious_malloc(n * sizeof(T)));
        }

        void deallocate(pointer p, std::size_t n __attribute__((unused))) {
            // memory_allocator.deallocate(p, n * sizeof(T));
            content_oblivious_free(p);
        }

        template <typename U>
        struct rebind {
            using other = ContentObliviousAllocator<U>;
        };

    private:
        inline static MemoryAllocator<128> memory_allocator = MemoryAllocator<128>();
    };

    template <typename T, typename U>
    bool operator==(const ContentObliviousAllocator<T>&, const ContentObliviousAllocator<U>&) {
        return true;
    }

    template <typename T, typename U>
    bool operator!=(const ContentObliviousAllocator<T>&, const ContentObliviousAllocator<U>&) {
        return false;
    }
}

#endif
