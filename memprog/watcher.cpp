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

#include "memprog/watcher.hpp"

#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <boost/io/ios_state.hpp>
#include <iostream>
#include <system_error>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/programmer.hpp"

namespace osprey::memprog {
    PageFaultWatcher::PageFaultWatcher(const std::string& label, bool print_stats)
        : page_fault_latencies(label + "Page Fault", print_stats),
          continue_uffd_latencies(label + "Continue-UFFD", print_stats),
          zeropage_uffd_latencies(label + "ZeroPage-UFFD", print_stats),
          total_uffd_latencies(label + "Total UFFD", print_stats) {
        this->fault_fd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK);
        if (this->fault_fd == -1) {
            throw std::system_error(errno, std::generic_category(), "syscall(SYS_userfaultfd)");
        }

        struct uffdio_api api_info;
        api_info.api = UFFD_API;
        api_info.features = 0;
        if (ioctl(this->fault_fd, UFFDIO_API, &api_info) != 0) {
            close(this->fault_fd);
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_API)");
        }
    }

    PageFaultWatcher::PageFaultWatcher(int userfaultfd_fd, const std::string& label, bool print_stats)
        : fault_fd(userfaultfd_fd), page_fault_latencies(label + "Page Fault", print_stats),
          total_uffd_latencies(label + "Total UFFD", print_stats) {
    }

    PageFaultWatcher::~PageFaultWatcher() {
        close(this->fault_fd);
    }

    void PageFaultWatcher::watch_virtual_address_range(void* address, std::size_t length) {
        return;
        struct uffdio_register register_info;
        register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
        register_info.range.len = length;
        register_info.mode = UFFDIO_REGISTER_MODE_MISSING | UFFDIO_REGISTER_MODE_MINOR;
        if (ioctl(this->fault_fd, UFFDIO_REGISTER, &register_info) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_REGISTER)");
        }
    }

    void PageFaultWatcher::unwatch_virtual_address_range(void* address, std::size_t length) {
        return;
        struct uffdio_range range_info;
        range_info.start = reinterpret_cast<std::uintptr_t>(address);
        range_info.len = length;
        if (ioctl(this->fault_fd, UFFDIO_UNREGISTER, &range_info) != 0) {
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_UNREGISTER)");
        }
    }

    bool PageFaultWatcher::handle_pending_faults(AccessHandler& next_handler, std::size_t batch_size) {
        this->total_uffd_latencies.start_event();

        struct uffd_msg msgs[batch_size];
        ssize_t read_size = read(this->fault_fd, msgs, sizeof(msgs));
        if (read_size == 0) {
            std::cerr << "EOF on userfaultfd fd" << std::endl;
            return true;
        } else if (read_size == -1) {
            throw std::system_error(errno, std::generic_category(), "read");
        } else if (read_size % sizeof(msgs[0]) != 0) {
            throw std::runtime_error("Unexpected length of read from userfaultfd fd: " + std::to_string(read_size));
        }

        for (std::size_t i = 0; i * sizeof(msgs[0]) != read_size; i++) {
            struct uffd_msg& msg = msgs[i];

            if (msg.event != UFFD_EVENT_PAGEFAULT) {
                throw std::runtime_error("Unexpected userfaultfd event type: " +
                                         std::to_string(static_cast<int>(msg.event)));
            }

            this->page_fault_latencies.start_event();
            util::PageAddress page_address(msg.arg.pagefault.address);
            if (msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WRITE) {
                page_address.mark_write_page_address();
            }
            next_handler.handle_access(page_address);
            this->page_fault_latencies.finish_event();

            if ((msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_MINOR) != 0) {
                struct uffdio_continue continue_info;
                continue_info.range.start = msg.arg.pagefault.address;
                continue_info.range.len = osprey::lib::page_size;
                continue_info.mode = 0;

                this->continue_uffd_latencies.start_event();
                if (ioctl(this->fault_fd, UFFDIO_CONTINUE, &continue_info) == -1) {
                    if (errno == ESRCH) {
                        /* Process exited. */
                        return true;
                    } else {
                        throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_CONTINUE)");
                    }
                }
                this->continue_uffd_latencies.finish_event();
            } else {
                struct uffdio_zeropage zeropage_info;
                zeropage_info.range.start = msg.arg.pagefault.address;
                zeropage_info.range.len = lib::page_size;
                zeropage_info.mode = 0;

                this->zeropage_uffd_latencies.start_event();
                if (ioctl(this->fault_fd, UFFDIO_ZEROPAGE, &zeropage_info) == -1) {
                    if (errno == ESRCH) {
                        /* Process exited. */
                        return true;
                    } else {
                        throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_ZEROPAGE)");
                    }
                }
                this->zeropage_uffd_latencies.finish_event();
            }
        }

        for (std::size_t i = 0; i * sizeof(msgs[0]) != read_size; i++) {
            struct uffd_msg& msg = msgs[i];

            if (msg.event != UFFD_EVENT_PAGEFAULT) {
                throw std::runtime_error("Unexpected userfaultfd event type: " +
                                         std::to_string(static_cast<int>(msg.event)));
            }

            util::PageAddress page_address(msg.arg.pagefault.address);
            if (msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WRITE) {
                page_address.mark_write_page_address();
            }

            if (dynamic_cast<Buffered3POProgrammer*>(&next_handler)) {
                page_address.mark_asyncop_page_address();
                next_handler.handle_access(page_address);
            }
        }

        this->total_uffd_latencies.finish_event();

        return false;
    }

    void handle_page_faults(PageFaultWatcher& watcher, int exit_fd, AccessHandler& next_handler) {
        struct pollfd poll_fds[2];

        poll_fds[0].fd = watcher.get_userfaultfd_fd();
        poll_fds[0].events = POLLIN;

        poll_fds[1].fd = exit_fd;
        poll_fds[1].events = POLLIN;

        for (;;) {
            int rv = poll(poll_fds, 2, -1);
            if (rv == -1) {
                throw std::system_error(errno, std::generic_category(), "poll");
            }

            if (poll_fds[0].revents != 0) {
                if (poll_fds[0].revents != POLLIN) {
                    std::cerr << "Unexpected poll flags on userfaultfd file descriptor: " << std::hex << "0x"
                              << poll_fds[0].revents << std::dec << std::endl;
                    return;
                }

                if (watcher.handle_pending_faults(next_handler)) {
                    goto exit;
                }
            }

            if (poll_fds[1].revents != 0) {
                /* Exit signal */
                goto exit;
            }
        }

    exit:
        next_handler.finish();
    }

    void PageFaultWatcher::send_on_unix_socket(int unix_fd) {
        struct msghdr msg = {0};

        std::uint8_t ancillary_buffer[CMSG_SPACE(sizeof(this->fault_fd))];
        std::fill(&ancillary_buffer[0], &ancillary_buffer[sizeof(ancillary_buffer)], 0x00);

        msg.msg_control = ancillary_buffer;
        msg.msg_controllen = sizeof(ancillary_buffer);

        struct cmsghdr* control_msg = CMSG_FIRSTHDR(&msg);
        control_msg->cmsg_len = CMSG_LEN(sizeof(this->fault_fd));
        control_msg->cmsg_level = SOL_SOCKET;
        control_msg->cmsg_type = SCM_RIGHTS;
        *reinterpret_cast<int*>(CMSG_DATA(control_msg)) = this->fault_fd;

        if (sendmsg(unix_fd, &msg, 0) == -1) {
            throw std::system_error(errno, std::generic_category(), "sendmsg");
        }
    }

    PageFaultWatcher PageFaultWatcher::receive_from_unix_socket(int unix_fd, const std::string& label,
                                                                bool print_stats) {
        struct msghdr msg = {0};

        std::uint8_t ancillary_buffer[CMSG_SPACE(sizeof(int))];
        std::fill(&ancillary_buffer[0], &ancillary_buffer[sizeof(ancillary_buffer)], 0x00);

        msg.msg_control = ancillary_buffer;
        msg.msg_controllen = sizeof(ancillary_buffer);

        if (recvmsg(unix_fd, &msg, 0) == -1) {
            throw std::system_error(errno, std::generic_category(), "recvmsg");
        }

        struct cmsghdr* control_msg = CMSG_FIRSTHDR(&msg);
        if (control_msg == nullptr) {
            throw std::runtime_error("expected file descriptor, but no control data found");
        }
        if (control_msg->cmsg_len != CMSG_LEN(sizeof(int))) {
            throw std::runtime_error("expected file descriptor, but control data has unexpected_length " +
                                     std::to_string(control_msg->cmsg_len));
        }

        int fault_fd = *reinterpret_cast<int*>(CMSG_DATA(control_msg));
        return PageFaultWatcher(fault_fd, label, print_stats);
    }
}
