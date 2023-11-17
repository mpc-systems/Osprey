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

#ifndef OSPREY_LIB_ANNOTATION_HPP_
#define OSPREY_LIB_ANNOTATION_HPP_

#include <iostream>
#include <type_traits>

#include "lib/allocator.hpp"

namespace osprey::lib {
    /**
     * @brief A class or struct can be marked "content-oblivious"---that is,
     * configured for allocation and deallocation with Osprey's
     * content-oblivious memory allocator---by adding this class as a base
     * class.
     *
     */
    class ContentObliviousStructureBase {
    public:
        void* operator new(std::size_t count) {
            std::cout << "Invoking custom allocator (operator new), count " << count << std::endl;
            return content_oblivious_malloc(count);
        }

        void* operator new[](std::size_t count) {
            std::cout << "Invoking custom allocator (operator new[]), count " << count << std::endl;
            return content_oblivious_malloc(count);
        }

        void* operator new(std::size_t count, std::align_val_t al) {
            std::cout << "Invoking custom allocator (alignment-aware operator new), count " << count << std::endl;
            /* TODO: handle "al" */
            return content_oblivious_malloc(count);
        }

        void* operator new[](std::size_t count, std::align_val_t al) {
            std::cout << "Invoking custom allocator (alignment-aware operator new[]), count " << count << std::endl;
            /* TODO: handle "al" */
            return content_oblivious_malloc(count);
        }

        void operator delete(void* ptr) {
            std::cout << "Invoking custom deallocator (operator delete)" << std::endl;
            content_oblivious_free(ptr);
        }

        void operator delete[](void* ptr) {
            std::cout << "Invoking custom deallocator (operator delete[])" << std::endl;
            content_oblivious_free(ptr);
        }

        void operator delete(void* ptr, std::align_val_t al) {
            std::cout << "Invoking custom deallocator (alignment-aware operator delete)" << std::endl;
            /* TODO: handle "al" */
            content_oblivious_free(ptr);
        }

        void operator delete[](void* ptr, std::align_val_t al) {
            std::cout << "Invoking custom deallocator (alignment-aware operator delete[])" << std::endl;
            /* TODO: handle "al" */
            content_oblivious_free(ptr);
        }
    };

    /**
     * @brief Satisfied by structures marked as "content-oblivious" by
     * inheritance from `ContentObliviousStructureBase`.
     *
     * @tparam T The type marked as "content-oblivious."
     */
    template <class T>
    concept ContentObliviousStructure = std::is_base_of<ContentObliviousStructureBase, T>::value;
}

namespace std {
    /**
     * @brief Specialization of std::allocator for structures marked as
     * "content-oblivious."
     *
     * This specialization is compliant with C++20, but other versions
     * of C++ may require additional members.
     *
     * @tparam T The type marked as "content-oblivious."
     */
    template <osprey::lib::ContentObliviousStructure T>
    class allocator<T> {
    public:
        using value_type = T;
        using size_type = size_t;
        using difference_type = ptrdiff_t;
        using propagate_on_container_move_assignment = true_type;
        using is_always_equal = true_type;

        constexpr allocator() noexcept {
        }

        constexpr allocator(const allocator& other) noexcept {
        }

        template <class U>
        constexpr allocator(const allocator<U>& other) noexcept {
        }

        constexpr ~allocator() {
        }

        [[nodiscard]] constexpr T* allocate(size_t n) {
            if (is_constant_evaluated()) {
                /*
                 * TODO: Handle constexpr content-oblivious allocation???
                 * For now, we just give up and fall back to regular memory
                 * allocation. There shouldn't be a huge amount of constexpr
                 * dynamic memory allocation, anyway.
                 */
                return static_cast<T*>(::operator new(sizeof(T) * n));
            }
            cout << "Invoking custom allocator (std::allocator), size " << n << endl;
            return static_cast<T*>(osprey::lib::content_oblivious_malloc(sizeof(T) * n));
        }

        constexpr void deallocate(T* p, size_t n) {
            if (is_constant_evaluated()) {
                /* See comment in `allocate` member function. */
                ::operator delete(p);
                return;
            }
            cout << "Invoking custom deallocator (std::allocator), size " << n << endl;
            osprey::lib::content_oblivious_free(p);
        }
    };
}

#endif
