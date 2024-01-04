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

#include <cstdlib>
#include <forward_list>
#include <iostream>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

#include "lib/annotation.hpp"

/* A type. This models a type in a cryptography library containing only content-oblivious data. */

class A : public osprey::lib::ContentObliviousStructureBase {
public:
    A() {
        std::cout << "Invoking \"A\" constructor" << std::endl;
    }

private:
    std::uint64_t field0;
    double field1;
};

/* This tries allocating A objects in various ways to make sure the custom allocator is being invoked where needed. */

int main(int argc, char** argv) {
    {
        std::cout << "About to allocate single with new..." << std::endl;
        A* a_ptr = new A;
        std::cout << "Allocated at address: " << a_ptr << std::endl;
        std::cout << std::endl;

        std::cout << "About to deallocate single with delete..." << std::endl;
        delete a_ptr;
        std::cout << std::endl;
    }

    {
        std::cout << "About to allocate single with std::unique_ptr..." << std::endl;
        std::unique_ptr<A> a_ptr = std::make_unique<A>();
        std::cout << "Allocated at address: " << a_ptr << std::endl;
        std::cout << std::endl;

        std::cout << "About to deallocate single with std::unique_ptr..." << std::endl;
    }
    std::cout << std::endl;

    {
        std::cout << "About to allocate array with new[]..." << std::endl;
        A* a_array_ptr = new A[10];
        std::cout << std::endl;

        std::cout << "About to deallocate array with delete[]..." << std::endl;
        delete[] a_array_ptr;
        std::cout << std::endl;
    }

    {
        std::cout << "About to create std::vector of length 1..." << std::endl;
        std::vector<A> a_vec(1);
        std::cout << std::endl;

        std::cout << "About to append to std::vector..." << std::endl;
        a_vec.emplace_back();
        std::cout << std::endl;

        std::cout << "About to deallocate std::vector..." << std::endl;
    }

    {
        std::cout << "About to create std::forward_list..." << std::endl;
        std::forward_list<A> a_list(1);
        std::cout << std::endl;

        std::cout << "About to prepend to std::forward_list..." << std::endl;
        a_list.emplace_front();
        std::cout << std::endl;

        std::cout << "About to deallocate std::forward_list..." << std::endl;
    }

    std::cout << std::endl;

    return EXIT_SUCCESS;
}
