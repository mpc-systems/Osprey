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

#ifndef OSPREY_LIB_ENVIRONMENT_HPP_
#define OSPREY_LIB_ENVIRONMENT_HPP_

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace osprey::lib {
    static constexpr const int memprog_fd = 161;
    static constexpr const int parent_comm_fd = 162;

    enum class Mode : std::uint8_t {
        Unrecognized = 0,
        Unset = 1,
        Programmed = 2,
        Speculative = 3,
    };

    enum class TracingAlgorithm : std::uint8_t {
        Unrecognized = 0,
        Unset = 1,
        Microset = 2,
        FIFO = 3,
    };

    enum class ProgrammingAlgorithm : std::uint8_t {
        Unrecognized = 0,
        Unset = 1,
        WatchOnly = 2,
        WatchDebug = 3,
        Parent = 4,
        Buffered3PO = 5,
    };

    class Environment {
    public:
        static const Environment& get();

        inline Mode get_mode() const {
            return this->mode;
        }

        inline bool is_speculative_mode() const {
            return this->get_mode() == Mode::Speculative;
        }

        inline bool is_programmed_mode() const {
            return this->get_mode() == Mode::Programmed;
        }

        inline std::size_t get_aliased_segment_size() const {
            return this->aliased_segment_size;
        }

        inline std::size_t get_window_size() const {
            return this->window_size;
        }

        inline TracingAlgorithm get_tracing_algorithm() const {
            return this->tracing_algorithm;
        }

        inline std::size_t get_lookahead() const {
            return this->lookahead;
        }

        inline std::size_t get_mem_limit_low() const {
            return this->mem_limit_low;
        }

        inline std::size_t get_mem_limit_high() const {
            return this->mem_limit_high;
        }

        inline std::size_t get_mem_limit_max() const {
            return this->mem_limit_max;
        }

        inline std::size_t get_batch_size() const {
            return this->batch_size;
        }

        inline ProgrammingAlgorithm get_programming_algorithm() const {
            return this->programming_algorithm;
        }

    private:
        Environment();

        Mode mode;
        std::size_t aliased_segment_size;
        std::size_t window_size;
        TracingAlgorithm tracing_algorithm;
        std::size_t lookahead;
        std::size_t mem_limit_low;
        std::size_t mem_limit_high;
        std::size_t mem_limit_max;
        std::size_t batch_size;
        ProgrammingAlgorithm programming_algorithm;
    };

    static inline void osprey_fail_perror(std::string message) {
        /* Think about what to do here? */
        std::perror(message.c_str());
        std::exit(1);
    }

    static inline void osprey_fail(std::string message) {
        /* Think about what to do here? */
        std::cerr << message << std::endl;
        std::exit(1);
    }
}

#endif
