#ifndef OSPREY_LIB_WATCHER_SETUP_HPP_
#define OSPREY_LIB_WATCHER_SETUP_HPP_

#include <cstdlib>

namespace osprey::lib {
    class PageFaultWatcherSetup {
    public:
        PageFaultWatcherSetup();
        virtual ~PageFaultWatcherSetup();

        void watch_virtual_address_range(void* address, std::size_t length);
        void send_on_unix_socket(int unix_fd);

    protected:
        PageFaultWatcherSetup(int userfaultfd_fd);

        int fault_fd;
    };
}

#endif
