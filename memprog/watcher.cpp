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

#include "lib/page_allocator.hpp"

namespace osprey::memprog {
    PageFaultWatcher::PageFaultWatcher(int userfaultfd_fd) : PageFaultWatcherSetup(userfaultfd_fd) {
    }

    PageFaultWatcher PageFaultWatcher::receive_from_unix_socket(int unix_fd) {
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
        return PageFaultWatcher(fault_fd);
    }

    void PageFaultWatcher::print_faults(int exit_fd) {
        struct pollfd poll_fds[2];
        poll_fds[0].fd = this->fault_fd;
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
                    std::cerr << "Unexpected poll flags on userfaultfd fd" << std::endl;
                    return;
                }

                struct uffd_msg msgs[PageFaultWatcher::userfaultfd_batch_size];
                int read_size = read(this->fault_fd, msgs, sizeof(msgs));
                if (read_size == 0) {
                    std::cerr << "EOF on userfaultfd fd" << std::endl;
                    return;
                } else if (read_size == -1) {
                    throw std::system_error(errno, std::generic_category(), "read");
                } else if (read_size % sizeof(msgs[0]) != 0) {
                    throw std::runtime_error("Unexpected length of read from userfaultfd fd: " +
                                             std::to_string(read_size));
                }

                for (std::size_t i = 0; i * sizeof(msgs[0]) != read_size; i++) {
                    struct uffd_msg& msg = msgs[i];

                    if (msg.event != UFFD_EVENT_PAGEFAULT) {
                        throw std::runtime_error("Unexpected userfaultfd event type: " +
                                                 std::to_string(static_cast<int>(msg.event)));
                    }

                    {
                        boost::io::ios_flags_saver ifs(std::cout);
                        std::cout << "Page fault: " << std::hex << msg.arg.pagefault.address << std::endl;
                    }

                    if ((msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_MINOR) != 0) {
                        struct uffdio_continue continue_info;
                        continue_info.range.start = msg.arg.pagefault.address;
                        continue_info.range.len = osprey::lib::page_size;
                        continue_info.mode = 0;

                        if (ioctl(this->fault_fd, UFFDIO_CONTINUE, &continue_info) == -1) {
                            if (errno == ESRCH) {
                                /* Process exited. */
                                return;
                            } else {
                                throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_CONTINUE)");
                            }
                        }
                    } else {
                        struct uffdio_zeropage zeropage_info;
                        zeropage_info.range.start = msg.arg.pagefault.address;
                        zeropage_info.range.len = osprey::lib::page_size;
                        zeropage_info.mode = 0;

                        if (ioctl(this->fault_fd, UFFDIO_ZEROPAGE, &zeropage_info) == -1) {
                            if (errno == ESRCH) {
                                /* Process exited. */
                                return;
                            } else {
                                throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_ZEROPAGE)");
                            }
                        }
                    }
                }
            }
            if (poll_fds[1].revents != 0) {
                /* Exit signal */
                return;
            }
        }
    }
}
