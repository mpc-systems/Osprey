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

#include <fcntl.h>
#include <unistd.h>

#include <boost/io/ios_state.hpp>
#include <iomanip>
#include <iostream>
#include <string>
#include <system_error>
#include <thread>

namespace osprey::memprog {
    void read_accesses(int input_fd, AccessHandler& handler) {
        std::uint8_t buffer[sizeof(std::uintptr_t)];
        for (;;) {
            ssize_t bytes_read = 0;
            do {
                ssize_t rv = read(input_fd, &buffer[bytes_read], sizeof(buffer) - bytes_read);
                if (rv == 0) {
                    goto finished;
                } else if (rv < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    throw std::system_error(errno, std::generic_category(), "read");
                } else {
                    bytes_read += rv;
                }
            } while (bytes_read < sizeof(buffer));

            std::uintptr_t* page_access_ptr = reinterpret_cast<std::uintptr_t*>(&buffer[0]);
            handler.handle_access(util::PageAddress(*page_access_ptr));
        }

    finished:
        handler.finish();
    }

    NoOpSinkHandler::NoOpSinkHandler() {
    }

    void NoOpSinkHandler::handle_access(util::PageAddress page_access) {
        (void) page_access;
    }

    void NoOpSinkHandler::finish() {
    }

    DebugAccessHandler::DebugAccessHandler(const std::string& name, AccessHandler& next_handler)
        : label(name), next(next_handler) {
    }

    void DebugAccessHandler::handle_access(util::PageAddress page_access) {
        boost::io::ios_flags_saver ifs(std::cout);

        std::cout << this->label << ": 0x" << std::setfill('0') << std::setw(sizeof(std::uintptr_t) << 1) << std::hex
                  << static_cast<std::uintptr_t>(page_access) << std::endl;

        this->next.handle_access(page_access);
    }

    void DebugAccessHandler::finish() {
        std::cout << this->label << ": Finished" << std::endl;

        this->next.finish();
    }

    OutputAccessHandler::OutputAccessHandler(int output_fd, AccessHandler& next_handler)
        : fd(output_fd), next(next_handler), page_address_buffer(), page_address_batch(), writing(false) {
    }

    void OutputAccessHandler::handle_access(util::PageAddress page_access) {
        if (this->page_address_batch.empty()) {
            while (!this->page_address_buffer.empty() &&
                   this->page_address_batch.size() < this->page_address_batch.capacity()) {
                this->page_address_batch.push_back(this->page_address_buffer.front());
                this->page_address_buffer.pop();
            }
        }

        if (this->page_address_batch.size() == this->page_address_batch.capacity()) {
            this->page_address_buffer.push(page_access);
        } else {
            this->page_address_batch.push_back(page_access);
        }

        if (this->page_address_batch.size() == this->page_address_batch.capacity()) {
            if (!this->writing.exchange(true)) {
                std::thread([this]() {
                    std::size_t total_bytes = this->page_address_batch.size() * sizeof(util::PageAddress);
                    std::size_t written_bytes = 0;
                    while (written_bytes < total_bytes) {
                        ssize_t rv =
                            write(this->fd, reinterpret_cast<void*>(this->page_address_batch.data() + written_bytes),
                                  total_bytes - written_bytes);
                        if (rv < 0) {
                            if (errno != EAGAIN) {
                                throw std::system_error(errno, std::generic_category(), "write");
                            }
                        } else {
                            written_bytes += rv;
                        }
                    }
                    this->page_address_batch.clear();
                    this->writing.store(false);
                }).detach();
            }
        }

        this->next.handle_access(page_access);
    }

    void OutputAccessHandler::finish() {
        std::cerr << "Finished in OutputAccessHandler" << std::endl;

        int pipe_flag = fcntl(this->fd, F_GETFL);
        if (pipe_flag == -1) {
            throw std::system_error(errno, std::generic_category(), "fcntl");
        }
        if (fcntl(this->fd, F_SETFL, pipe_flag & ~O_NONBLOCK) == -1) {
            throw std::system_error(errno, std::generic_category(), "fcntl");
        }

        while (!this->page_address_buffer.empty()) {
            util::PageAddress front_page_access = this->page_address_buffer.front();
            ssize_t rv = write(this->fd, reinterpret_cast<void*>(&front_page_access), sizeof(front_page_access));
            if (rv == sizeof(front_page_access)) {
                this->page_address_buffer.pop();
            } else if (rv < 0) {
                throw std::system_error(errno, std::generic_category(), "write");
            } else {
                throw std::runtime_error("Partial write");
            }
        }
        std::cerr << "Finished emptying buffer in OutputAccessHandler" << std::endl;
        close(this->fd);
        this->next.finish();
    }

    OutputStreamAccessHandler::OutputStreamAccessHandler(std::ostream& output_stream, AccessHandler& next_handler)
        : output(output_stream), next(next_handler) {
    }

    void OutputStreamAccessHandler::handle_access(util::PageAddress page_access) {
        const char* page_access_bytes = reinterpret_cast<char*>(&page_access);
        this->output.write(page_access_bytes, sizeof(page_access));
        this->next.handle_access(page_access);
    }

    void OutputStreamAccessHandler::finish() {
        this->output.flush();
        this->next.finish();
    }
}
