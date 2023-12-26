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

#ifndef OSPREY_MEMPROG_WATCHER_HPP_
#define OSPREY_MEMPROG_WATCHER_HPP_

#include <cstdlib>

#include "lib/watcher_setup.hpp"
#include "memprog/handler.hpp"

namespace osprey::memprog {
    class PageFaultWatcher : public lib::PageFaultWatcherSetup {
    public:
        static PageFaultWatcher receive_from_unix_socket(int unix_fd);

        void watch_faults(int exit_fd, AccessHandler& next_handler);

    private:
        static constexpr const std::size_t userfaultfd_batch_size = 8;

        PageFaultWatcher(int userfaultfd_fd);
    };
}

#endif
