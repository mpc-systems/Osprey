#include "lib/watcher_setup.hpp"

#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <iostream>
#include <system_error>

namespace osprey::lib {
    PageFaultWatcherSetup::PageFaultWatcherSetup() {
        this->fault_fd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
        if (this->fault_fd == -1) {
            throw std::system_error(errno, std::generic_category(), "syscall(SYS_userfaultfd)");
        }

        struct uffdio_api api_info;
        api_info.api = UFFD_API;
        api_info.features = UFFD_FEATURE_MISSING_SHMEM | UFFD_FEATURE_MINOR_SHMEM;
        if (ioctl(this->fault_fd, UFFDIO_API, &api_info) != 0) {
            close(this->fault_fd);
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_API)");
        }
    }

    PageFaultWatcherSetup::PageFaultWatcherSetup(int userfaultfd_fd) : fault_fd(userfaultfd_fd) {
    }

    PageFaultWatcherSetup::~PageFaultWatcherSetup() {
        close(this->fault_fd);
    }

    void PageFaultWatcherSetup::watch_virtual_address_range(void* address, std::size_t length) {
        struct uffdio_register register_info;
        register_info.range.start = reinterpret_cast<std::uintptr_t>(address);
        register_info.range.len = length;
        register_info.mode = UFFDIO_REGISTER_MODE_MISSING | UFFDIO_REGISTER_MODE_MINOR;
        if (ioctl(this->fault_fd, UFFDIO_REGISTER, &register_info) != 0) {
            close(this->fault_fd);
            throw std::system_error(errno, std::generic_category(), "ioctl(UFFDIO_REGISTER)");
        }
    }

    void PageFaultWatcherSetup::send_on_unix_socket(int unix_fd) {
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
}
