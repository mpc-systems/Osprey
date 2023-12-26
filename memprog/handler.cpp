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

#include "memprog/handler.hpp"

#include <boost/io/ios_state.hpp>
#include <iomanip>
#include <iostream>
#include <string>

namespace osprey::memprog {
    NoOpSinkHandler::NoOpSinkHandler() {
    }

    void NoOpSinkHandler::handle_access(std::uintptr_t page_access) {
        (void) page_access;
    }

    void NoOpSinkHandler::finish() {
    }

    DebugAccessHandler::DebugAccessHandler(const std::string& name, AccessHandler& next_handler)
        : label(name), next(next_handler) {
    }

    void DebugAccessHandler::handle_access(std::uintptr_t page_access) {
        boost::io::ios_flags_saver ifs(std::cout);

        std::cout << this->label << ": 0x" << std::setfill('0') << std::setw(sizeof(std::uintptr_t) << 1) << std::hex
                  << page_access << std::endl;

        this->next.handle_access(page_access);
    }

    void DebugAccessHandler::finish() {
        std::cout << this->label << ": Finished" << std::endl;

        this->next.finish();
    }

    WriteAccessHandler::WriteAccessHandler(std::ostream& output_stream, AccessHandler& next_handler)
        : output(output_stream), next(next_handler) {
    }

    void WriteAccessHandler::handle_access(std::uintptr_t page_access) {
        const char* page_access_bytes = reinterpret_cast<char*>(&page_access);
        this->output.write(page_access_bytes, sizeof(page_access));
        this->next.handle_access(page_access);
    }

    void WriteAccessHandler::finish() {
        this->output.flush();
        this->next.finish();
    }
}
