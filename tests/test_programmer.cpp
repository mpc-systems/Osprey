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

#define BOOST_TEST_DYN_LINK

#include <boost/test/unit_test.hpp>
#include <cstdint>

#include "lib/page_allocator.hpp"
#include "memprog/circbuffer.hpp"
#include "memprog/programmer.hpp"
#include "util/address.hpp"

class MemoryProgrammerTester : public osprey::memprog::MemoryProgrammer {
public:
    MemoryProgrammerTester() : osprey::memprog::MemoryProgrammer(-1) {
    }

    void handle_access(osprey::util::PageAddress page_address) override {
    }

    void finish() override {
    }

    bool is_mapped(std::uintptr_t address) {
        return this->MemoryProgrammer::is_mapped(address);
    }

    void unmap_page(std::uintptr_t page_address) {
        return this->MemoryProgrammer::unmap_page(page_address);
    }
};

BOOST_AUTO_TEST_CASE(test_map_unmap) {
    MemoryProgrammerTester programmer;

    void* page = osprey::lib::content_oblivious_page_allocate(1);
    std::uintptr_t page_address = reinterpret_cast<std::uintptr_t>(page);

    BOOST_CHECK(!programmer.is_mapped(page_address));

    *static_cast<std::uint32_t*>(page) = 0xa110ca7e;
    BOOST_CHECK(programmer.is_mapped(page_address));

    programmer.unmap_page(page_address);
    BOOST_CHECK(!programmer.is_mapped(page_address));

    std::uint32_t read_value = *static_cast<std::uint32_t*>(page);
    BOOST_CHECK(programmer.is_mapped(page_address));
    BOOST_CHECK_EQUAL(read_value, 0xa110ca7e);
}
