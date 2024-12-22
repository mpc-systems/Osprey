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

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cout << argv[0] << "num_pages num_scans" << std::endl;
        return EXIT_FAILURE;
    }

    std::size_t num_pages = static_cast<std::size_t>(std::stoull(argv[1]));
    std::size_t num_scans = static_cast<std::size_t>(std::stoull(argv[2]));

    void* pages = osprey::lib::content_oblivious_page_allocate(num_pages);
    // void* pages = mmap(NULL, num_pages * osprey::lib::page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
    // -1, 0);
    volatile std::uint8_t* data = reinterpret_cast<volatile std::uint8_t*>(pages);

    for (std::size_t i = 0; i != num_scans; i++) {
        std::uint8_t write_value;
        switch (i & 0x3) {
        case 0x0:
            write_value = 0x00;
            break;
        case 0x1:
            write_value = 0xa2;
            break;
        case 0x2:
            write_value = 0xb4;
            break;
        case 0x3:
            write_value = 0xc5;
            break;
        default:
            __builtin_unreachable();
        }
        std::cout << "Prefetching " << i << std::endl;
        std::cin.get();
        madvise((void*) data, num_pages * osprey::lib::page_size, MADV_WILLNEED);
        std::cout << "Prefaulting " << i << std::endl;
        std::cin.get();
        madvise((void*) data, num_pages * osprey::lib::page_size, 26);
        std::cout << "Writing " << i << std::endl;
        std::cin.get();
        std::fill(&data[0], &data[num_pages * osprey::lib::page_size], write_value);
        std::cout << "Pageouting " << i << std::endl;
        std::cin.get();
        madvise((void*) data, num_pages * osprey::lib::page_size, MADV_PAGEOUT);
        std::cout << "Reclaiming " << i << std::endl;
        std::cin.get();
        madvise((void*) data, num_pages * osprey::lib::page_size, 24);
    }

    munmap((void*) pages, num_pages * osprey::lib::page_size);

    return EXIT_SUCCESS;
}
