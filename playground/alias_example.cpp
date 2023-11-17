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

#include "lib/page_allocator.hpp"

int main(int argc, char** argv) {
    void* a_ptr;
    void* b_ptr;
    std::uint8_t* a;
    std::uint8_t* b;
    std::uint8_t result;

    std::cout << "Allocating content-oblivious Page A... ";
    a_ptr = osprey::lib::content_oblivious_page_allocate(1);
    std::cout << "done. Address: " << a_ptr << std::endl;

    std::cout << "Allocating content-oblivious Page B... ";
    b_ptr = osprey::lib::content_oblivious_page_allocate(1);
    std::cout << "done. Address: " << b_ptr << std::endl;

    a = reinterpret_cast<std::uint8_t*>(a_ptr);
    b = reinterpret_cast<std::uint8_t*>(b_ptr);

    std::cout << "Writing 'a' to Page A... ";
    a[0] = 'a';
    std::cout << "done." << std::endl;

    std::cout << "Writing 'b' to Page B... ";
    b[0] = 'b';
    std::cout << "done." << std::endl;

    std::cout << "Reading Page A... ";
    result = a[0];
    std::cout << "got '" << result << "'" << std::endl;

    std::cout << "Reading Page B... ";
    result = b[0];
    std::cout << "got '" << result << "'" << std::endl;

    return EXIT_SUCCESS;
}
