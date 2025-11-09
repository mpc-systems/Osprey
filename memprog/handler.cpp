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

#include "memprog/threadhook.hpp"

namespace osprey::memprog {
	NoOpSinkHandler::NoOpSinkHandler() {
	}

	void NoOpSinkHandler::handle_access(util::PageAddress page_access) {
		(void) page_access;
	}

	void NoOpSinkHandler::finish() {
	}

	DebugAccessHandler::DebugAccessHandler(const std::string& name, std::unique_ptr<AccessHandler> next_handler)
		: label(name), next(std::move(next_handler)) {
	}

	void DebugAccessHandler::handle_access(util::PageAddress page_access) {
		boost::io::ios_flags_saver ifs(std::cout);

		std::cout << this->label << ": 0x" << std::setfill('0') << std::setw(sizeof(std::uintptr_t) << 1) << std::hex
				  << static_cast<std::uintptr_t>(page_access) << std::endl;

		this->next->handle_access(page_access);
	}

	void DebugAccessHandler::finish() {
		std::cout << this->label << ": Finished" << std::endl;

		this->next->finish();
	}

	OutputAccessHandler::OutputAccessHandler(std::uint32_t tid, std::unique_ptr<AccessHandler> next_handler)
		: tid(tid), next(std::move(next_handler)), page_address_ipqueue(getoid(tid)), writing(false) {
	}

	void OutputAccessHandler::handle_access(util::PageAddress page_access) {
		if (this->page_address_ipqueue.valid()) {
			this->page_address_ipqueue.push(page_access);

			if (this->page_address_ipqueue.size() == this->page_address_ipqueue.capacity()) {
				this->page_address_ipqueue.pause();
			}
		}

		this->next->handle_access(page_access);
	}

	void OutputAccessHandler::finish() {
		std::cerr << "Finished in OutputAccessHandler" << std::endl;

		if (this->page_address_ipqueue.valid()) {
			std::cerr << "Remain ipqueue size: " << this->page_address_ipqueue.size() << std::endl;

			while (this->page_address_ipqueue.size() == this->page_address_ipqueue.capacity()) {
				std::this_thread::yield();
			}
			this->page_address_ipqueue.push(util::PageAddress::make_exiting_page_address());

			std::cerr << "Made exiting page address" << std::endl;

			this->page_address_ipqueue.deconstruct();
		}

		std::cerr << "Finished emptying buffer in OutputAccessHandler" << std::endl;
		this->next->finish();
	}

	bool OutputAccessHandler::paused() {
		return this->page_address_ipqueue.valid() && this->page_address_ipqueue.paused();
	}

	OutputStreamAccessHandler::OutputStreamAccessHandler(
		std::ostream& output_stream, std::unique_ptr<AccessHandler> next_handler
	)
		: output(output_stream), next(std::move(next_handler)) {
	}

	void OutputStreamAccessHandler::handle_access(util::PageAddress page_access) {
		const char* page_access_bytes = reinterpret_cast<char*>(&page_access);
		this->output.write(page_access_bytes, sizeof(page_access));
		this->next->handle_access(page_access);
	}

	void OutputStreamAccessHandler::finish() {
		this->output.flush();
		this->next->finish();
	}
}
