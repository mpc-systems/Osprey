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

#include <cstdint>
#include <cstdlib>
#include <iostream>

#include "lib/allocator.hpp"

int main(int argc, char** argv) {
    void* a_1024;
    void* b_1024;
    void* c_1024;
    void* d_1024;
    void* a_128;
    void* a_6144;

    osprey::lib::AllocatorStats stats;

    std::cout << "Initial allocator statistics: " << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "Allocating 1024 bytes..." << std::endl;
    a_1024 = osprey::lib::content_oblivious_malloc(1024);
    std::cout << "Allocate at address: " << a_1024 << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 6144 bytes..." << std::endl;
    a_6144 = osprey::lib::content_oblivious_malloc(6144);
    std::cout << "Allocate at address: " << a_6144 << std::endl;
    std::cout << "Note: this should not interfere with addresses and should be padded out to 4096 multiples."
              << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 128 bytes..." << std::endl;
    a_128 = osprey::lib::content_oblivious_malloc(128);
    std::cout << "Allocate at address: " << a_128 << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 1024 bytes..." << std::endl;
    b_1024 = osprey::lib::content_oblivious_malloc(1024);
    std::cout << "Allocate at address: " << b_1024 << std::endl;
    std::cout << "Note: this should be contiguous with the previous 1024 byte allocation address." << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nFreeing 1024 bytes..." << std::endl;
    osprey::lib::content_oblivious_free(a_1024);
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 1024 bytes..." << std::endl;
    c_1024 = osprey::lib::content_oblivious_malloc(1024);
    std::cout << "Allocate at address: " << c_1024 << std::endl;
    std::cout << "Note: this should be the same as the first 1024 byte address." << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nFill up one slab for 1024 bytes..." << std::endl;
    std::cout << "Allocate at address: " << osprey::lib::content_oblivious_malloc(1024) << std::endl;
    std::cout << "Allocate at address: " << osprey::lib::content_oblivious_malloc(1024) << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 1024 bytes..." << std::endl;
    d_1024 = osprey::lib::content_oblivious_malloc(1024);
    std::cout << "Allocate at address: " << d_1024 << std::endl;
    std::cout << "Note: this should be on a new slab." << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nFreeing 1024 bytes..." << std::endl;
    osprey::lib::content_oblivious_free(b_1024);
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nFreeing 1024 bytes..." << std::endl;
    osprey::lib::content_oblivious_free(c_1024);
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nAllocating 1024 bytes..." << std::endl;
    std::cout << "Allocate at address: " << osprey::lib::content_oblivious_malloc(1024) << std::endl;
    std::cout << "Note: this should be on the first slab and not the most recently created slab." << std::endl;
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    std::cout << "\nFreeing 6144 bytes..." << std::endl;
    osprey::lib::content_oblivious_free(a_6144);
    osprey::lib::get_allocator_stats(stats);
    std::cout << "Memory efficiency: " << stats.memory_efficiency() << std::endl;

    return EXIT_SUCCESS;
}
