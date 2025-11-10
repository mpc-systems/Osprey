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

#ifndef OSPREY_MEMPROG_HANDLER_HPP_
#define OSPREY_MEMPROG_HANDLER_HPP_

#include <cstdint>
#include <ostream>
#include <queue>
#include <string>
#include <atomic>
#include <functional>

#include "util/address.hpp"
#include "util/fixedvector.hpp"
#include "util/interprocessqueue.hpp"

namespace osprey::memprog {
	class AccessHandler {
	public:
		virtual ~AccessHandler() {
		}

		virtual void handle_access(util::PageAddress page_address) = 0;
		virtual void finish() = 0;

		virtual void handle_remain_access(util::PageAddress page_address) {
		}

		virtual void async_handle_access_with_callback(util::PageAddress page_address, std::function<void()> callback) {
		}

		virtual void clear_stats() {
		}

		virtual void bootstrap() {
		}

		virtual bool paused() {
			return false;
		}

		virtual int getpkey() {
			return -1;
		}
	};

	class NoOpSinkHandler final : public AccessHandler {
	public:
		NoOpSinkHandler();

		void handle_access(util::PageAddress page_access) override;
		void finish() override;
	};

	class DebugAccessHandler final : public AccessHandler {
	public:
		DebugAccessHandler(const std::string& name, std::unique_ptr<AccessHandler> next_handler);

		void handle_access(util::PageAddress page_address) override;
		void finish() override;

	private:
		std::string label;
		std::unique_ptr<AccessHandler> next;
	};

	class OutputAccessHandler final : public AccessHandler {
	public:
		OutputAccessHandler(std::uint32_t tid, std::unique_ptr<AccessHandler> next_handler);

		void handle_access(util::PageAddress page_address) override;
		void finish() override;
		bool paused() override;

	private:
		std::uint32_t tid;
		std::unique_ptr<AccessHandler> next;

		util::InterProcessQueue<util::PageAddress, true> page_address_ipqueue;
		std::atomic<bool> writing;
	};

	class OutputStreamAccessHandler final : public AccessHandler {
	public:
		OutputStreamAccessHandler(std::ostream& output_stream, std::unique_ptr<AccessHandler> next_handler);

		void handle_access(util::PageAddress page_address) override;
		void finish() override;

	private:
		std::ostream& output;
		std::unique_ptr<AccessHandler> next;
	};
}

#endif
