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

#include "lib/page.hpp"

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

    class PageAddress {
    public:
        PageAddress() = delete;

        PageAddress(std::uintptr_t page_address) : page_address_(page_address) {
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

        inline bool is_updated_page_address() const {
            return this->page_address_ & updated_page_address;
        }

        inline void mark_updated_page_address() {
            this->page_address_ |= updated_page_address;
        }

        inline void unmark_updated_page_address() {
            this->page_address_ &= ~updated_page_address;
        }

        inline bool is_consumed_page_address() const {
            return this->page_address_ & consumed_page_address;
        }

        inline void mark_consumed_page_address() {
            this->page_address_ |= consumed_page_address;
        }

    private:
        static constexpr const std::uintptr_t uintptr_unit = 1;

        static constexpr const std::uintptr_t invalid_page_address = uintptr_unit << 63;
        static constexpr const std::uintptr_t initial_page_address = uintptr_unit << 62;
        static constexpr const std::uintptr_t skipped_page_address = uintptr_unit << 61;
        static constexpr const std::uintptr_t exiting_page_address = uintptr_unit << 60;

        static constexpr const std::uintptr_t write_page_address = uintptr_unit << 0;
        static constexpr const std::uintptr_t prefetched_page_address = uintptr_unit << 1;
        static constexpr const std::uintptr_t cleaned_page_address = uintptr_unit << 2;
        static constexpr const std::uintptr_t asyncop_page_address = uintptr_unit << 3;
        static constexpr const std::uintptr_t updated_page_address = uintptr_unit << 4;
        static constexpr const std::uintptr_t consumed_page_address = uintptr_unit << 5;

        std::uintptr_t get_page_address() const {
            return this->page_address_ & lib::page_base_mask & ((uintptr_unit << 48) - 1);
        }

        std::uintptr_t page_address_;
    };
}

#endif
