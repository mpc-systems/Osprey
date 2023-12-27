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

#include "lib/environment.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

namespace osprey::lib {
    Mode detect_mode() {
        const char* mode_env_string = std::getenv("OSPREY_MODE");
        if (mode_env_string == nullptr) {
            return Mode::Unset;
        } else if (std::strcmp(mode_env_string, "PROGRAMMED") == 0) {
            return Mode::Programmed;
        } else if (std::strcmp(mode_env_string, "SPECULATIVE") == 0) {
            return Mode::Speculative;
        } else {
            return Mode::Unrecognized;
        }
    }

    std::size_t detect_window_size() {
        const char* window_size_env_string = std::getenv("OSPREY_WINDOW_SIZE");
        if (window_size_env_string == nullptr) {
            return 0;
        } else {
            return static_cast<std::size_t>(std::stoull(window_size_env_string));
        }
    }

    Environment::Environment() {
        this->mode = detect_mode();
        this->window_size = detect_window_size();
    }

    const Environment& Environment::get() {
        static Environment detected_environment;
        return detected_environment;
    }
}
