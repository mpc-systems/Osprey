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

#ifndef OSPREY_UTIL_OVERLAY_HPP_
#define OSPREY_UTIL_OVERLAY_HPP_

#include <filesystem>
#include <list>
#include <string>

namespace osprey::util {
    static const std::string overlay_dir_prefix = "osprey-overlay";
    static const int overlay_dir_rand_len = 8;

    static const std::string overlay_root_suffix = "/overlay-root";
    static const std::string overlay_upper_suffix = "/overlay-upper";
    static const std::string overlay_work_suffix = "/overlay-work";

    class Overlay {
    public:
        static std::unique_ptr<Overlay> create_overlay();
        void use_overlay() const;
        void cleanup_overlay(bool preserve_dir);
        static void delete_all_overlays();

    private:
        Overlay(std::string name, std::filesystem::path cwd_on_creation,
                std::list<std::pair<std::string, std::string>> mount_lineage);

        static std::string gen_rand_overlay_name();
        static std::list<std::pair<std::string, std::string>> discover_mount_lineage(std::filesystem::path p);
        static void check_exists_and_make_directory(std::string directory_path);
        void perform_mount(std::string mount_path, std::string unique_id) const;
        static void unmount_overlay(std::list<std::pair<std::string, std::string>> mount_lineage,
                                    const std::string& name, bool silence_err);
        static void delete_directories(const std::string& name);

        std::string name;
        std::filesystem::path cwd_on_creation;
        std::list<std::pair<std::string, std::string>> mount_lineage;
    };
}

#endif
