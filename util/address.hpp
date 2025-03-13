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

#ifndef OSPREY_UTIL_ADDRESS_HPP_
#define OSPREY_UTIL_ADDRESS_HPP_

#include <sys/uio.h>

#include <cstdint>
#include <cstdlib>
#include <tuple>
#include <vector>

#include "lib/environment.hpp"
#include "lib/page.hpp"

namespace osprey::util {
    class PageAddress {
    public:
        PageAddress() = delete;

        PageAddress(std::uintptr_t page_address) : page_address_(page_address) {
        }

        PageAddress(const PageAddress& other) : page_address_(other.page_address_) {
        }

        static PageAddress make_empty_page_address() {
            return PageAddress(0);
        }

        static PageAddress make_invalid_page_address() {
            return PageAddress(invalid_page_address);
        }

        static PageAddress make_initial_page_address() {
            return PageAddress(initial_page_address | invalid_page_address);
        }

        static PageAddress make_skipped_page_address() {
            return PageAddress(skipped_page_address | invalid_page_address);
        }

        static PageAddress make_exiting_page_address() {
            return PageAddress(exiting_page_address | invalid_page_address);
        }

        operator std::uintptr_t() const {
            return this->get_page_address();
        }

        inline bool operator==(const PageAddress& other) const {
            return static_cast<std::uintptr_t>(*this) == static_cast<std::uintptr_t>(other);
        }

        inline bool operator<(const PageAddress& other) const {
            return static_cast<std::uintptr_t>(*this) < static_cast<std::uintptr_t>(other);
        }

        inline bool is_invalid_page_address() const {
            return this->page_address_ & invalid_page_address;
        }

        inline void mark_invalid_page_address() {
            this->page_address_ |= invalid_page_address;
        }

        inline bool is_initial_page_address() const {
            return this->page_address_ & initial_page_address;
        }

        inline void mark_initial_page_address() {
            this->page_address_ |= initial_page_address;
        }

        inline bool is_skipped_page_address() const {
            return this->page_address_ & skipped_page_address;
        }

        inline void mark_skipped_page_address() {
            this->page_address_ |= skipped_page_address;
        }

        inline bool is_exiting_page_address() const {
            return this->page_address_ & exiting_page_address;
        }

        inline void mark_exiting_page_address() {
            this->page_address_ |= exiting_page_address;
        }

        inline bool is_write_page_address() const {
            return this->page_address_ & write_page_address;
        }

        inline void mark_write_page_address() {
            this->page_address_ |= write_page_address;
        }

        inline bool is_prefetched_page_address() const {
            return this->page_address_ & prefetched_page_address;
        }

        inline void mark_prefetched_page_address() {
            this->page_address_ |= prefetched_page_address;
        }

        inline bool is_cleaned_page_address() const {
            return this->page_address_ & cleaned_page_address;
        }

        inline void mark_cleaned_page_address() {
            this->page_address_ |= cleaned_page_address;
        }

        inline bool is_asyncop_page_address() const {
            return this->page_address_ & asyncop_page_address;
        }

        inline void mark_asyncop_page_address() {
            this->page_address_ |= asyncop_page_address;
        }

        inline bool is_nofree_page_address() const {
            return this->page_address_ & nofree_page_address;
        }

        inline void mark_nofree_page_address() {
            this->page_address_ |= nofree_page_address;
        }

        static constexpr const std::uintptr_t uintptr_unit = 1;

        static constexpr const std::uintptr_t invalid_page_address = uintptr_unit << 63;
        static constexpr const std::uintptr_t initial_page_address = uintptr_unit << 62;
        static constexpr const std::uintptr_t skipped_page_address = uintptr_unit << 61;
        static constexpr const std::uintptr_t exiting_page_address = uintptr_unit << 60;

        static constexpr const std::uintptr_t write_page_address = uintptr_unit << 0;
        static constexpr const std::uintptr_t prefetched_page_address = uintptr_unit << 1;
        static constexpr const std::uintptr_t cleaned_page_address = uintptr_unit << 2;
        static constexpr const std::uintptr_t asyncop_page_address = uintptr_unit << 3;
        static constexpr const std::uintptr_t nofree_page_address = uintptr_unit << 4;

        static std::uintptr_t mask_page_address(std::uintptr_t page_address) {
            return page_address & lib::page_base_mask & ((uintptr_unit << 48) - 1);
        }

    private:
        std::uintptr_t get_page_address() const {
            return PageAddress::mask_page_address(this->page_address_);
        }

        std::uintptr_t page_address_;
    };
}

namespace osprey::lib {
    void content_oblivious_record_access(std::pair<std::uint64_t, util::PageAddress> page_address);
}

namespace osprey::util {
    class AddressVectorizer {
    public:
        AddressVectorizer(std::size_t initial_capacity = 1024);

        bool add_range(void* address, std::size_t length);

        inline std::tuple<const struct iovec*, std::size_t> get_vector() const {
            return std::make_tuple(this->vectorized.data(), this->vectorized.size());
        }

        inline void clear() {
            this->vectorized.clear();
        }

    private:
        std::vector<struct iovec> vectorized;
    };

    inline void record_access_range(const std::vector<std::pair<std::uintptr_t, std::size_t>>& accesses, bool write) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        std::uint64_t timestamp = ts.tv_sec * 1000000000 + ts.tv_nsec;
        for (std::pair<std::uintptr_t, std::size_t> access : accesses) {
            if (access.second == 0) {
                continue;
            }
            for (std::uintptr_t i = PageAddress::mask_page_address(access.first); i < access.first + access.second;
                 i += lib::page_size) {
                PageAddress page_address(i);
                if (write) {
                    page_address.mark_write_page_address();
                }
                lib::content_oblivious_record_access({timestamp, page_address});
            }
        }
    }

    template <typename T>
    inline void touch(const T& data) {
        if (std::is_integral<T>::value) {
            *(const volatile std::uint8_t*) &data;
        }
    }

    template <typename T>
    inline void touch(T& data) {
        if (std::is_integral<T>::value) {
            *(volatile std::uint8_t*) &data = 0;
        }
    }

    template <typename>
    struct is_tuple : std::false_type {};
    template <typename... T>
    struct is_tuple<std::tuple<T...>> : std::true_type {};

    const bool is_speculative = lib::Environment::get().is_speculative_mode();

#define touch_or_execute(data, func)                                                                                   \
    {                                                                                                                  \
        if constexpr (osprey::util::is_tuple<decltype(data)>::value) {                                                 \
            if (osprey::util::is_speculative) {                                                                        \
                std::apply(                                                                                            \
                    [](auto&&... args) {                                                                               \
                        (osprey::util::touch(args), ...);                                                              \
                    },                                                                                                 \
                    data);                                                                                             \
            } else {                                                                                                   \
                func(data);                                                                                            \
            }                                                                                                          \
        } else {                                                                                                       \
            func(data);                                                                                                \
        }                                                                                                              \
    }

#define OSPREY_TOUCH(data, write, ret, retval)                                                                         \
    if (osprey::util::is_speculative) {                                                                                \
        osprey::util::record_access_range(data.get_memory_layout(), write);                                            \
        if (ret)                                                                                                       \
            return retval;                                                                                             \
    }

#define OSPREY_TOUCH_RANGE(start, size, write, ret, retval)                                                            \
    if (osprey::util::is_speculative) {                                                                                \
        std::vector<std::pair<std::uintptr_t, std::size_t>> accesses = {{start, size}};                                \
        osprey::util::record_access_range(accesses, write);                                                            \
        if (ret)                                                                                                       \
            return retval;                                                                                             \
    }
}

#endif
