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

#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/program_options.hpp>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

#include "lib/environment.hpp"
#include "lib/page_allocator.hpp"
#include "memprog/watcher.hpp"

namespace po = boost::program_options;

struct OspreyConfig {
    const char* osprey_name;
    bool speculate_only;

    int program_argc;
    char** program_argv;
};

struct SpeculativeProcessInfo {
    pid_t child_pid;
    int child_comm_fd;
    int exit_fd;
    std::thread backing_thread;
};

void print_usage(const char* osprey_name) {
    std::cout << "Usage: " << osprey_name << " [options] [target program invocation and arguments]" << std::endl;
    std::cout << "Hint: use the '--help' option for a description of the available options" << std::endl;
}

void launch_speculative_process(SpeculativeProcessInfo& speculative_info, int program_argc, char** program_argv) {
    /* For parent-child communication. */
    int comm_fd[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, comm_fd) == -1) {
        std::perror("socketpair");
        std::exit(EXIT_FAILURE);
    }

    int child_comm_fd = comm_fd[0];

    pid_t child_pid = fork();
    if (child_pid == 0) {
        /* Set speculative mode for the spawned process. */
        if (setenv("OSPREY_MODE", "SPECULATIVE", 1) != 0) {
            std::perror("setenv");
            std::exit(EXIT_FAILURE);
        }

        /* Set up communication with parent. */
        close(comm_fd[0]);
        if (fcntl(osprey::lib::parent_comm_fd, F_GETFD) != -1 || errno != EBADF) {
            std::cerr << "Fatal error: existing file descriptor conflicts with osprey::lib::parent_comm_fd"
                      << std::endl;
            std::exit(EXIT_FAILURE);
        }
        if (dup2(comm_fd[1], osprey::lib::parent_comm_fd) == -1) {
            std::perror("dup2");
            std::exit(EXIT_FAILURE);
        }
        close(comm_fd[1]);

        // {
        //     /* Quick experiment */
        //     // void* test = osprey::lib::content_oblivious_page_allocate(1);
        //     std::uint8_t* test = reinterpret_cast<std::uint8_t*>(osprey::lib::content_oblivious_memory_region_base);
        //     std::fill(&test[0], &test[UINT64_C(2) << 30], 0xb4);
        //     std::cout << "About to rescan..." << std::endl;
        //     std::fill(&test[0], &test[UINT64_C(2) << 30], 0xa5);
        //     std::cout << "Value on page 0 is: " << static_cast<int>(test[0]) << std::endl;
        //     std::cout << "Value on page 1 is: " << static_cast<int>(test[4096]) << std::endl;
        //     std::cout << "Value on last page is: " << static_cast<int>(test[(UINT64_C(2) << 30) - 1]) << std::endl;
        // }

        int rv = execvp(program_argv[0], program_argv);
        (void) rv;
        std::cout << "Could not start target program \"" << program_argv[0] << "\": " << std::strerror(errno)
                  << std::endl;
        std::exit(EXIT_FAILURE);
    } else if (child_pid > 0) {
        close(comm_fd[1]);

        speculative_info.child_pid = child_pid;
        speculative_info.child_comm_fd = child_comm_fd;

        return;
    } else {
        std::perror("fork");
        std::exit(EXIT_FAILURE);
    }
    __builtin_unreachable();
}

void speculative_backing_thread_function(const SpeculativeProcessInfo& speculative_info) {
    osprey::memprog::PageFaultWatcher child_watcher =
        osprey::memprog::PageFaultWatcher::receive_from_unix_socket(speculative_info.child_comm_fd);

    child_watcher.print_faults(speculative_info.exit_fd);

    /* No more communication with the child is necessary. */
    close(speculative_info.child_comm_fd);
}

int speculate_only(OspreyConfig& config) {
    if (config.program_argc == 0) {
        std::cout << "Error: missing program invocation" << std::endl;
        print_usage(config.osprey_name);
        return EXIT_FAILURE;
    }

    SpeculativeProcessInfo speculative_info;

    launch_speculative_process(speculative_info, config.program_argc, config.program_argv);
    speculative_info.exit_fd = eventfd(0, EFD_NONBLOCK);
    if (speculative_info.exit_fd == -1) {
        std::perror("eventfd");
        return EXIT_FAILURE;
    }
    speculative_info.backing_thread = std::thread([&speculative_info]() {
        speculative_backing_thread_function(speculative_info);
    });

    int child_status;
    if (waitpid(speculative_info.child_pid, &child_status, 0) != speculative_info.child_pid) {
        std::perror("waitpid");
        return EXIT_FAILURE;
    }

    /* Child has exited; now signal for the backing thread to exit, and wait for it to do so. */
    {
        const constexpr std::uint64_t one = 1;
        if (write(speculative_info.exit_fd, &one, sizeof(one)) == -1) {
            std::perror("write");
            return EXIT_FAILURE;
        }
    }
    speculative_info.backing_thread.join();

    /* Some additional cleanup. */
    if (close(speculative_info.exit_fd) != 0) {
        std::perror("close");
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}

bool parse_osprey_args(OspreyConfig& config, int osprey_argc, char** osprey_argv) {
    config.osprey_name = osprey_argv[0];

    po::options_description global_opts("Global options");
    global_opts.add_options()("help", "produce help message")("speculate-only", "only run speculative pass");

    po::variables_map vm;
    po::parsed_options parsed = po::parse_command_line(osprey_argc, osprey_argv, global_opts);
    po::store(parsed, vm);
    po::notify(vm);

    if (vm.contains("help")) {
        std::cout << global_opts << std::endl;
        return true;
    }

    config.speculate_only = vm.contains("speculate-only");

    return false;
}

int main(int argc, char** argv) {
    if (argc == 1) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    /*
     * Ascertain which command-line arguments are for the Osprey driver
     * program and which specify the program invocation. To do so, we
     * look for the first argument that doesn't start with "-". That's
     * assumed to be the start of the program invocation.
     */
    int osprey_argc = argc;
    char** osprey_argv = argv;
    int program_argc = 0;
    char** program_argv = nullptr;
    for (int i = 1; i != argc; i++) {
        if (argv[i][0] != '-') {
            osprey_argc = i;
            osprey_argv = argv;
            program_argc = argc - i;
            program_argv = &argv[i];
            break;
        }
    }

    /* Parse arguments to the Osprey driver program. */
    OspreyConfig config;
    {
        bool exit_now = false;
        try {
            exit_now = parse_osprey_args(config, osprey_argc, osprey_argv);
        } catch (const po::error& e) {
            std::cout << "Error parsing Osprey configuration: " << e.what() << std::endl;
            print_usage(osprey_argv[0]);
            exit_now = true;
        } catch (const std::invalid_argument& e) {
            std::cout << e.what() << std::endl;
            print_usage(osprey_argv[0]);
            exit_now = true;
        }

        if (exit_now) {
            return EXIT_FAILURE;
        }

        config.program_argc = program_argc;
        config.program_argv = program_argv;
    }

    if (config.speculate_only) {
        return speculate_only(config);
    } else {
        std::cout << "Only \"speculate only\" mode is currently supported" << std::endl;
        return EXIT_FAILURE;
    }
}
