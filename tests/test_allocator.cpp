/*
 * Copyright (C) 2024 The Osprey Authors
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

#define BOOST_TEST_DYN_LINK

#include <boost/test/unit_test.hpp>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#include "lib/allocator.hpp"
#include "lib/page_allocator.hpp"

class AllocatorTester : public osprey::lib::SlabAllocator {
public:
    AllocatorTester() : osprey::lib::SlabAllocator() {
    }
};

BOOST_AUTO_TEST_CASE(test_malloc_and_free_across_slabs) {
    AllocatorTester allocator;
    osprey::lib::AllocatorStats stats;

    void* a_1024 = allocator.allocate_object(1024);
    void* b_1024 = allocator.allocate_object(1024);
    std::uintptr_t a_addr = reinterpret_cast<std::uintptr_t>(a_1024);
    std::uintptr_t b_addr = reinterpret_cast<std::uintptr_t>(b_1024);
    BOOST_CHECK_EQUAL(a_addr + 1024, b_addr);

    void* c_128 = allocator.allocate_object(128);
    std::uintptr_t c_addr = reinterpret_cast<std::uintptr_t>(c_128);
    BOOST_CHECK_NE(b_addr + 1024, c_addr);

    for (int i = 0; i < 6; i++) {
        allocator.allocate_object(1024);
    }
    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_before = stats.num_slabs;

    allocator.allocate_object(1024);
    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_after = stats.num_slabs;
    BOOST_CHECK_EQUAL(num_slabs_before + 1, num_slabs_after);

    void* d_1024 = allocator.allocate_object(1024);
    std::uintptr_t d_addr = reinterpret_cast<std::uintptr_t>(d_1024);
    allocator.free_object(d_1024);
    void* e_1024 = allocator.allocate_object(1024);
    std::uintptr_t e_addr = reinterpret_cast<std::uintptr_t>(e_1024);
    BOOST_CHECK_EQUAL(d_addr, e_addr);
}

BOOST_AUTO_TEST_CASE(test_multiple_unfilled_slabs) {
    AllocatorTester allocator;
    osprey::lib::AllocatorStats stats;

    /* Fill one slab */
    allocator.allocate_object(1024);
    void* a_1024 = allocator.allocate_object(1024);
    std::uintptr_t a_addr = reinterpret_cast<std::uintptr_t>(a_1024);
    for (int i = 0; i < 6; i++) {
        allocator.allocate_object(1024);
    }
    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_before = stats.num_slabs;

    /* One entry in second slab */
    allocator.allocate_object(1024);
    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_after = stats.num_slabs;
    BOOST_CHECK_EQUAL(num_slabs_before + 1, num_slabs_after);

    /* Should fill the most filled slab first */
    allocator.free_object(a_1024);
    void* d_1024 = allocator.allocate_object(1024);
    std::uintptr_t d_addr = reinterpret_cast<std::uintptr_t>(d_1024);
    BOOST_CHECK_EQUAL(a_addr, d_addr);
}

BOOST_AUTO_TEST_CASE(test_large_malloc) {
    AllocatorTester allocator;
    osprey::lib::AllocatorStats stats;

    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_before = stats.num_slabs;
    void* a_6144 = allocator.allocate_object(6144);
    allocator.get_allocator_statistics(stats);
    std::uint64_t num_slabs_after = stats.num_slabs;
    BOOST_CHECK_EQUAL(num_slabs_before + 1, num_slabs_after);
}

BOOST_AUTO_TEST_CASE(test_get_object_size) {
    AllocatorTester allocator;
    osprey::lib::AllocatorStats stats;

    void* a_128 = allocator.allocate_object(128);
    BOOST_CHECK_EQUAL(allocator.get_object_size(a_128), 128);

    void* a_1024 = allocator.allocate_object(1024);
    BOOST_CHECK_EQUAL(allocator.get_object_size(a_1024), 1024);

    void* a_6144 = allocator.allocate_object(6144);
    BOOST_CHECK_EQUAL(allocator.get_object_size(a_6144), 6144);

    void* a_98304 = allocator.allocate_object(98304);
    BOOST_CHECK_EQUAL(allocator.get_object_size(a_98304), 98304);
}
