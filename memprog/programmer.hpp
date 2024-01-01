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

#ifndef OSPREY_MEMPROG_PROGRAMMER_HPP_
#define OSPREY_MEMPROG_PROGRAMMER_HPP_

#include <cstdint>

#include "memprog/watcher.hpp"

namespace osprey::memprog {
    class MemoryProgrammer {
    public:
        MemoryProgrammer(int target_process_fd, PageFaultWatcher& page_fault_watcher);
        virtual ~MemoryProgrammer();

    protected:
        PageFaultWatcher& watcher;

        bool is_mapped(std::uintptr_t address);
        void unmap_page(std::uintptr_t page_address);

    private:
        int target_fd;
        int pagemap_fd;
    };
}

#endif
