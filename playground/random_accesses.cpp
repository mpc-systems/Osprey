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
#include <cstring>
#include <fstream>
#include <iostream>
#include <ostream>
#include <random>
#include <string>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cout << argv[0] << "num_pages num_accesses seed" << std::endl;
        return EXIT_FAILURE;
    }

    std::ofstream data_file("random_accesses.txt");
    const char* overlay_data = "This should only be in the overlay.\n";
    data_file.write(overlay_data, std::strlen(overlay_data));
    data_file.close();

    std::size_t num_pages = static_cast<std::size_t>(std::stoull(argv[1]));
    std::size_t num_accesses = static_cast<std::size_t>(std::stoull(argv[2]));
    std::size_t seed = static_cast<std::size_t>(std::stoull(argv[3]));

    void* pages = osprey::lib::content_oblivious_page_allocate(num_pages);
    volatile std::uint8_t* data = reinterpret_cast<volatile std::uint8_t*>(pages);

    std::mt19937 rng(seed);
    std::uniform_int_distribution<std::size_t> random_page_idx(0, num_pages - 1);

    for (std::size_t i = 0; i != num_accesses; i++) {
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

        std::size_t page_idx = random_page_idx(rng);
        std::size_t byte_idx = page_idx * osprey::lib::page_size;
        std::fill(&data[byte_idx], &data[byte_idx + osprey::lib::page_size], write_value);
    }

    return EXIT_SUCCESS;
}
