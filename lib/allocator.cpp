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
#include <boost/dynamic_bitset.hpp>
#include <cassert>
#include <cstring>
#include <iostream>
#include <memory>
#include <unordered_map>

#include "lib/page_allocator.hpp"
#include "lib/priority_queue.hpp"

namespace osprey::lib {
    using ObjectSize = std::size_t;
    using FreeSlotCount = std::uint64_t;
    using SlabPageAddress = std::uintptr_t;
    using PagePointer = void*;

    struct Slab {
        SlabPageAddress pages;
        boost::dynamic_bitset<> available_slots;
        ObjectSize object_size;

        Slab(SlabPageAddress pages, FreeSlotCount free_slot_count, ObjectSize object_size)
            : pages(pages), available_slots(free_slot_count), object_size(object_size) {
            available_slots.flip();
        }
    };

    struct FreeSlabsStore {
        PriorityQueue<FreeSlotCount, SlabPageAddress> available_slabs;
    };

    class SlabAllocator {
    public:
        SlabAllocator(std::uint64_t pages_per_slab)
            : pages_per_slab(pages_per_slab), slab_size(page_size * pages_per_slab) {
        }

        void* allocate_object(ObjectSize object_size) {
            if (object_size <= 0) {
                return nullptr;
            }

            this->actual_bytes_needed += object_size;

            if (object_size > this->slab_size) {
                std::uint64_t num_pages =
                    (object_size + (this->slab_size - 1)) / this->slab_size * this->pages_per_slab;
                this->pages_directly_allocated += num_pages;
                PagePointer allocated = content_oblivious_page_allocate(num_pages);
                this->direct_allocations[allocated] = object_size;
                return allocated;
            }

            FreeSlabsStore& slab_store = this->slabs_store[object_size];

            FreeSlotCount free_slot_count;
            Slab* slab;
            if (slab_store.available_slabs.empty()) {
                void* pages = content_oblivious_page_allocate(this->pages_per_slab);
                SlabPageAddress base_page_addr = reinterpret_cast<std::uintptr_t>(pages);
                free_slot_count = this->slab_size / object_size;
                Slab* new_slab = new Slab{base_page_addr, free_slot_count, object_size};
                slab = new_slab;
                this->slab_lookup[base_page_addr] = slab;
                slab_store.available_slabs.insert(free_slot_count, slab->pages);
            } else {
                const std::pair<FreeSlotCount, SlabPageAddress>& fullest_slab = slab_store.available_slabs.min();
                free_slot_count = fullest_slab.first;
                slab = this->slab_lookup[fullest_slab.second];
            }

            if constexpr (slab_allocator_debug) {
                std::cout << "[DEBUG] Free slot count before is: " << free_slot_count << std::endl;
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

        void free_object(void* ptr) {
            SlabPageAddress ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);
            SlabPageAddress slab_base_addr = ptr_addr - (ptr_addr % this->slab_size);

            ObjectSize object_size;
            auto slab_lookup_it = this->slab_lookup.find(slab_base_addr);
            if (slab_lookup_it != this->slab_lookup.end()) {
                Slab* slab = slab_lookup_it->second;
                object_size = slab->object_size;
                FreeSlabsStore& slab_store = this->slabs_store[object_size];
                if (slab->available_slots.none()) {
                    slab_store.available_slabs.insert(1, slab_base_addr);
                } else {
                    FreeSlotCount free_slot_count = slab_store.available_slabs.get_key(slab_base_addr);
                    slab_store.available_slabs.increase_key(free_slot_count + 1, slab_base_addr);
                }
                slab->available_slots.flip((ptr_addr % this->slab_size) / object_size);
            } else {
                assert(this->direct_allocations.contains(ptr));
                object_size = this->direct_allocations[ptr];
                this->pages_directly_allocated -=
                    (object_size + (this->slab_size - 1)) / this->slab_size * this->pages_per_slab;
            }
            this->actual_bytes_needed -= object_size;
        }

        ObjectSize get_object_size(void* ptr) {
            SlabPageAddress ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);
            SlabPageAddress slab_base_addr = ptr_addr - (ptr_addr % this->slab_size);

            ObjectSize object_size;
            auto slab_lookup_it = this->slab_lookup.find(slab_base_addr);
            if (slab_lookup_it == this->slab_lookup.end()) {
                return 0;
            }
            Slab* slab = slab_lookup_it->second;
            return slab->object_size;
        }

        /** Statistics */

        void get_allocator_statistics(AllocatorStats& stats) {
            stats.num_slab_stores = this->slabs_store.size();
            stats.num_slabs = this->slab_lookup.size();
            stats.slab_store_metadata_size = this->slabs_store.size() * sizeof(FreeSlabsStore);
            stats.slab_metadata_size = this->slab_lookup.size() * sizeof(Slab);
            stats.num_slab_pages_allocated = this->pages_per_slab * this->slab_lookup.size();
            stats.num_slab_bytes_allocated = this->slab_size * this->slab_lookup.size();
            stats.total_pages_allocated =
                this->pages_per_slab * this->slab_lookup.size() + this->pages_directly_allocated;
            stats.total_bytes_allocated =
                this->slab_size * this->slab_lookup.size() + (this->pages_directly_allocated * page_size);
            stats.actual_bytes_needed = this->actual_bytes_needed;
        }

    private:
        std::unordered_map<PagePointer, ObjectSize> direct_allocations;
        std::unordered_map<ObjectSize, FreeSlabsStore> slabs_store;
        std::unordered_map<SlabPageAddress, Slab*> slab_lookup;
        std::uint64_t pages_per_slab;
        std::uint64_t slab_size;

        /* Statistics */
        std::uint64_t pages_directly_allocated;
        std::uint64_t actual_bytes_needed;
    };

    static std::unique_ptr<SlabAllocator> slab_allocator =
        std::make_unique<SlabAllocator>(1); /* TODO: set pages per slab */

    void* content_oblivious_malloc(std::size_t size) {
        return slab_allocator->allocate_object(size);
    }

    void content_oblivious_free(void* ptr) {
        slab_allocator->free_object(ptr);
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
            std::size_t old_size = slab_allocator->get_object_size(ptr);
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

    void get_allocator_stats(osprey::lib::AllocatorStats& stats) {
        slab_allocator->get_allocator_statistics(stats);
    }
}
