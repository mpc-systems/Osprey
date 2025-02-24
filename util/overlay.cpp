/*
 * Copyright (C) 2024 The Osprey Authors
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

#include "util/overlay.hpp"

#include <fcntl.h>
#include <mntent.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

// #include <boost/random/random_device.hpp>
// #include <boost/random/uniform_int_distribution.hpp>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <ostream>
#include <unordered_map>
#include <random>

#include "lib/environment.hpp"

namespace osprey::util {
    std::unique_ptr<Overlay> Overlay::create_overlay() {
        const std::string name = gen_rand_overlay_name();

        std::filesystem::path cwd = std::filesystem::current_path();
        std::list<std::pair<std::string, std::string>> mount_lineage = discover_mount_lineage(cwd);
        std::unique_ptr<Overlay> new_overlay = std::unique_ptr<Overlay>(new Overlay(name, cwd, mount_lineage));

        check_exists_and_make_directory(name);
        for (std::list<std::pair<std::string, std::string>>::iterator it = mount_lineage.begin();
             it != mount_lineage.end(); it++) {
            std::string full_path = name + it->first;
            if (it->first == "/") {
                check_exists_and_make_directory(full_path + overlay_root_suffix);
                full_path = name;
            } else {
                full_path = full_path + it->second;
            }
            check_exists_and_make_directory(full_path);
            check_exists_and_make_directory(full_path + overlay_work_suffix);
            check_exists_and_make_directory(full_path + overlay_upper_suffix);
        }

        return new_overlay;
    }

    void Overlay::use_overlay() const {
        for (std::list<std::pair<std::string, std::string>>::const_iterator it = this->mount_lineage.begin();
             it != this->mount_lineage.end(); it++) {
            this->perform_mount(it->first, it->second);
        }
        const std::string new_root = this->cwd_on_creation.string() + "/" + name + overlay_root_suffix;
        if (chroot(new_root.c_str()) == -1) {
            osprey::lib::osprey_fail_perror("Change to overlay root failed");
        }
        if (chdir(this->cwd_on_creation.c_str()) == -1) {
            osprey::lib::osprey_fail_perror("Change to original dir in overlay failed");
        }
    }

    void Overlay::cleanup_overlay(bool preserve_dir) {
        unmount_overlay(this->mount_lineage, this->name, false);
        if (!preserve_dir)
            delete_directories(this->name);
    }

    void Overlay::delete_all_overlays() {
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::current_path())) {
            if (entry.path().filename().string().find(overlay_dir_prefix) != std::string::npos) {
                unmount_overlay(discover_mount_lineage(entry.path()), entry.path().filename(), true);
                delete_directories(entry.path().filename());
            }
        }
    }

    Overlay::Overlay(std::string name, std::filesystem::path cwd_on_creation,
                     std::list<std::pair<std::string, std::string>> mount_lineage)
        : name(name), cwd_on_creation(cwd_on_creation), mount_lineage(mount_lineage) {
    }

    std::string Overlay::gen_rand_overlay_name() {
        std::string chars("abcdefghijklmnopqrstuvwxyz"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                          "1234567890");
        std::random_device rng;
        std::uniform_int_distribution<> index_dist(0, chars.size() - 1);
        std::string rand_s;
        for (int i = 0; i < overlay_dir_rand_len; ++i) {
            rand_s += chars[index_dist(rng)];
        }
        return overlay_dir_prefix + "-" + rand_s;
    }

    std::list<std::pair<std::string, std::string>> Overlay::discover_mount_lineage(std::filesystem::path p) {
        std::list<std::pair<std::string, std::string>> lineage;
        if (p.string() == "/") {
            lineage.push_back(std::make_pair("/", std::to_string(lineage.size())));
        } else {
            lineage = discover_mount_lineage(p.parent_path());
            FILE* fp;
            if ((fp = setmntent("/proc/mounts", "r")) != nullptr) {
                struct mntent* mnt;
                while ((mnt = getmntent(fp))) {
                    if ((strcmp(mnt->mnt_type, "overlay") != 0) && (strcmp(mnt->mnt_dir, p.c_str()) == 0)) {
                        lineage.push_back(std::make_pair(p.string(), std::to_string(lineage.size())));
                    }
                }
                endmntent(fp);
            }
        }
        return lineage;
    }

    void Overlay::check_exists_and_make_directory(std::string directory_path) {
        struct stat s;
        if (stat(directory_path.c_str(), &s) == -1) {
            if (mkdirat(AT_FDCWD, directory_path.c_str(), 0755) == -1) {
                osprey::lib::osprey_fail_perror("Failed to make directory");
            }
        }
    }

    void Overlay::perform_mount(std::string mount_path, std::string unique_id) const {
        std::string lowerdir = mount_path;
        if (mount_path == "/") {
            mount_path = "";
            unique_id = "";
        }
        const std::string overlay_data = "lowerdir=" + lowerdir + ",upperdir=" + this->name + mount_path + unique_id +
                                         overlay_upper_suffix + ",workdir=" + this->name + mount_path + unique_id +
                                         overlay_work_suffix;
        if (mount("overlay", (this->name + overlay_root_suffix + mount_path).c_str(), "overlay", MS_NOATIME,
                  overlay_data.c_str()) == -1) {
            osprey::lib::osprey_fail_perror("Mount failed");
        }
    }

    void Overlay::unmount_overlay(std::list<std::pair<std::string, std::string>> mount_lineage, const std::string& name,
                                  bool silence_err) {
        if (chroot("/") == -1) {
            osprey::lib::osprey_fail_perror("Change to root failed");
        }
        for (std::list<std::pair<std::string, std::string>>::reverse_iterator rit = mount_lineage.rbegin();
             rit != mount_lineage.rend(); rit++) {
            std::string mount_point = name + overlay_root_suffix + rit->first;
            if (umount(mount_point.c_str())) {
                if (!silence_err)
                    osprey::lib::osprey_fail_perror("Unmount failed");
            }
        }
    }

    void Overlay::delete_directories(const std::string& name) {
        const std::string full_path = std::filesystem::current_path().string() + "/" + name;
        try {
            std::filesystem::remove_all(std::filesystem::path(full_path));
        } catch (const std::filesystem::filesystem_error& ex) {
            osprey::lib::osprey_fail_perror("Remove directories failed");
        }
    }
}
