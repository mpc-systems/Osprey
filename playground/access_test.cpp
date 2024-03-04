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
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

#include "lib/page.hpp"
#include "lib/page_allocator.hpp"

union page {
    std::uint8_t bytes[4096];
    std::uint16_t words[2048];
    std::uint32_t dwords[1024];
    std::uint64_t qwords[512];
};

int main(int argc, char** argv) {
    if (argc != 1) {
        std::cout << argv[0] << std::endl;
        return EXIT_FAILURE;
    }

    void* allocated = osprey::lib::content_oblivious_page_allocate(100);
    union page* pages = reinterpret_cast<union page*>(allocated);

    volatile std::uint64_t temp;
    int null_fd = open("access_test_output_file", O_WRONLY | O_CREAT | O_TRUNC);
    if (null_fd == -1) {
        std::perror("open(access_test_output_file, O_WRONLY)");
        return EXIT_FAILURE;
    }
    int zero_fd = open("/dev/zero", O_RDONLY);
    if (zero_fd == -1) {
        std::perror("open(/dev/zero, O_RDONLY)");
        return EXIT_FAILURE;
    }

    /* First access: read qword. */
    temp = pages[0].qwords[0];
    std::cout << "Finished access #1 (read qword)" << std::endl;

    /* Second access: write qword. */
    pages[1].qwords[0] = UINT64_C(0xa5a5a5a5a5a5a5a5);
    std::cout << "Finished access #2 (write qword)" << std::endl;

    /* Third access: write zero qword. */
    pages[2].qwords[0] = UINT64_C(0);
    std::cout << "Finished access #3 (write zero qword)" << std::endl;

    /* Fourth access: read qword across pages. */
    temp = reinterpret_cast<std::uint64_t&>(pages[3].dwords[1023]);
    std::cout << "Finished access #4 (read qword across two pages)" << std::endl;

    /* Fifth access: write qword across pages. */
    reinterpret_cast<std::uint64_t&>(pages[5].dwords[1023]) = UINT64_C(0);
    std::cout << "Finished access #5 (write qword across two pages)" << std::endl;

    /* Sixth access: read from page in kernel mode. */
    if (write(null_fd, &pages[7].bytes[0], 1) != 1) {
        std::perror("write(null_fd)");
        return EXIT_FAILURE;
    }
    std::cout << "Finished access #6 (read byte from page in kernel mode)" << std::endl;

    /* Seventh access: write to page in kernel mode. */
    if (read(zero_fd, &pages[8].bytes[0], 1) != 1) {
        std::perror("read(zero_fd)");
        return EXIT_FAILURE;
    }
    std::cout << "Finished access #7 (write byte to page in kernel mode)" << std::endl;

    /* Eighth access: madvise(MADV_POPULATE_READ). */
    if (madvise(&pages[9].bytes[0], sizeof(union page), MADV_POPULATE_READ) != 0) {
        std::perror("madvise(MADV_POPULATE_READ)");
        return EXIT_FAILURE;
    }
    std::cout << "Finished access #8 (MADV_POPULATE_READ)" << std::endl;

    /* Ninth access: madvise(MADV_POPULATE_WRITE). */
    if (madvise(&pages[10].bytes[0], sizeof(union page), MADV_POPULATE_WRITE) != 0) {
        std::perror("madvise(MADV_POPULATE_WRITE)");
        return EXIT_FAILURE;
    }
    std::cout << "Finished access #9 (MADV_POPULATE_WRITE)" << std::endl;

    return EXIT_SUCCESS;
}
