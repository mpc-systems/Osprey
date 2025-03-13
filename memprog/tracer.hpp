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

#ifndef OSPREY_MEMPROG_TRACER_HPP_
#define OSPREY_MEMPROG_TRACER_HPP_

#include <sys/uio.h>

#include <cstdint>
#include <queue>
#include <vector>

#include "memprog/handler.hpp"
#include "memprog/programmer.hpp"
#include "util/address.hpp"

namespace osprey::memprog {
    class Tracer : public AccessHandler {
        virtual void set_window_size(std::size_t window_size) = 0;
    };

    class MicrosetTracer final : public AccessHandler {
    public:
        MicrosetTracer(int target_process_fd, std::size_t window_size, AccessHandler& next_handler);
        void handle_access(util::PageAddress page_address) override;
        void finish() override;
        bool paused() override;

        void handle_remain_access(util::PageAddress page_address);

        void set_window_size(std::size_t window_size);

    private:
        void drain_microset();

        std::set<util::PageAddress> current_microset;
        int target_fd;
        std::size_t max_microset_size;
        AccessHandler& next;
    };

    class FIFOTracer final : public AccessHandler {
    public:
        FIFOTracer(int target_process_fd, std::size_t window_size, AccessHandler& next_handler);
        void handle_access(util::PageAddress page_address) override;
        void finish() override;

        void set_window_size(std::size_t window_size);

    private:
        void remove_access_from_window(std::uintptr_t page_address);

        std::queue<util::PageAddress> current_window;
        int target_fd;
        std::size_t max_window_size;
        AccessHandler& next;
    };
}

#endif
