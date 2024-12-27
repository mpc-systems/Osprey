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
    static Mode detect_mode() {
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

    template <typename T>
    static T detect_unsigned_integer(const char* env_var_name) {
        const char* var_string = std::getenv(env_var_name);
        if (var_string == nullptr) {
            return 0;
        } else {
            return static_cast<T>(std::stoull(var_string));
        }
    }

    static TracingAlgorithm detect_tracing_algorithm() {
        const char* tracing_algorithm_env_string = std::getenv("OSPREY_TRACING_ALGORITHM");
        if (tracing_algorithm_env_string == nullptr) {
            return TracingAlgorithm::Unset;
        } else if (std::strcmp(tracing_algorithm_env_string, "MICROSET") == 0) {
            return TracingAlgorithm::Microset;
        } else if (std::strcmp(tracing_algorithm_env_string, "FIFO") == 0) {
            return TracingAlgorithm::FIFO;
        } else {
            return TracingAlgorithm::Unrecognized;
        }
    }

    static ProgrammingAlgorithm detect_programming_algorithm() {
        const char* programming_algorithm_env_string = std::getenv("OSPREY_PROGRAMMING_ALGORITHM");
        if (programming_algorithm_env_string == nullptr) {
            return ProgrammingAlgorithm::Unset;
        } else if (std::strcmp(programming_algorithm_env_string, "WATCH_ONLY") == 0) {
            return ProgrammingAlgorithm::WatchOnly;
        } else if (std::strcmp(programming_algorithm_env_string, "WATCH_DEBUG") == 0) {
            return ProgrammingAlgorithm::WatchDebug;
        } else if (std::strcmp(programming_algorithm_env_string, "PARENT") == 0) {
            return ProgrammingAlgorithm::Parent;
        } else if (std::strcmp(programming_algorithm_env_string, "3PO") == 0) {
            return ProgrammingAlgorithm::Buffered3PO;
        } else {
            return ProgrammingAlgorithm::Unrecognized;
        }
    }

    Environment::Environment() {
        this->mode = detect_mode();
        this->aliased_segment_size = detect_unsigned_integer<std::size_t>("OSPREY_ALIASED_SEGMENT_SIZE");
        this->window_size = detect_unsigned_integer<std::size_t>("OSPREY_WINDOW_SIZE");
        this->tracing_algorithm = detect_tracing_algorithm();
        this->lookahead = detect_unsigned_integer<std::size_t>("OSPREY_LOOKAHEAD");
        this->mem_limit_low = detect_unsigned_integer<std::size_t>("OSPREY_MEM_LIMIT_LOW");
        this->mem_limit_high = detect_unsigned_integer<std::size_t>("OSPREY_MEM_LIMIT_HIGH");
        this->mem_limit_max = detect_unsigned_integer<std::size_t>("OSPREY_MEM_LIMIT_MAX");
        this->batch_size = detect_unsigned_integer<std::size_t>("OSPREY_BATCH_SIZE");
        this->programming_algorithm = detect_programming_algorithm();
    }

    const Environment& Environment::get() {
        static Environment detected_environment;
        return detected_environment;
    }
}
