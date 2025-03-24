#ifndef OSPREY_PFTRACER_PFTRACERWRAPPER_HPP_
#define OSPREY_PFTRACER_PFTRACERWRAPPER_HPP_

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>
#include <queue>
#include <set>
#include <system_error>
#include <vector>

#include "memprog/watcher.hpp"
#include "pftracer.skel.h"
#include "util/address.hpp"

namespace osprey::pftracer {
	static int process_pf_event(void* ctx, void* data, size_t data_sz) {
		if (data_sz != sizeof(long unsigned int) * 4 || data == NULL) {
			return 0;
		}

		long unsigned int* addr_data = reinterpret_cast<long unsigned int*>(data);
		memprog::access_page(
			static_cast<std::uint32_t>(addr_data[2]), {addr_data[0], util::PageAddress(addr_data[1])},
			memprog::PageAccessSource::EBPF
		);
		std::cerr << "Thread " << static_cast<std::uint32_t>(addr_data[2]) << " accessed page 0x" << std::hex
				  << addr_data[1] << std::dec << " at " << addr_data[0] << std::endl;
		return 0;
	}

	class PFTracerWrapper {
	public:
		PFTracerWrapper(std::size_t window_size, std::uintptr_t watch_address, std::size_t watch_size)
			: window_size_(window_size), watch_address_(watch_address), watch_size_(watch_size) {
			/* Set up libbpf errors and debug info callback */
			libbpf_set_print([](enum libbpf_print_level level, const char* format, va_list args) {
				return vfprintf(stderr, format, args);
			});

			this->skel_ = pftracer_bpf__open();
			if (!this->skel_) {
				throw std::system_error(errno, std::generic_category(), "pftracer_bpf__open()");
			}

			/* ensure BPF program only handles write() syscalls from our process */
			this->skel_->rodata->target_pid = getpid();
			this->skel_->rodata->wakeup_rb_size = this->window_size_ * sizeof(uint64_t);
			this->skel_->rodata->page_address_start = this->watch_address_;
			this->skel_->rodata->page_address_end = this->watch_address_ + this->watch_size_;
			this->skel_->rodata->write_page_address = util::PageAddress::write_page_address;

			/* Load & verify BPF programs */
			if (pftracer_bpf__load(this->skel_)) {
				throw std::system_error(errno, std::generic_category(), "pftracer_bpf__load()");
			}

			/* Attach tracepoint handler */
			if (pftracer_bpf__attach(this->skel_)) {
				throw std::system_error(errno, std::generic_category(), "pftracer_bpf__attach()");
			}

			this->rb_ = ring_buffer__new(bpf_map__fd(this->skel_->maps.rb), process_pf_event, NULL, NULL);
			if (!this->rb_) {
				throw std::system_error(errno, std::generic_category(), "ring_buffer__new()");
			}
		}

		~PFTracerWrapper() {
			ring_buffer__free(this->rb_);
			pftracer_bpf__destroy(this->skel_);
		}

		int poll_rb(int timeout) {
			return ring_buffer__poll(this->rb_, timeout);
		}

		int consume_rb() {
			int rv = ring_buffer__consume(this->rb_);
			return rv;
		}

	private:
		const std::size_t window_size_;
		const std::uintptr_t watch_address_;
		const std::size_t watch_size_;

		struct pftracer_bpf* skel_;
		struct ring_buffer* rb_;
	};
}

#endif // OSPREY_PFTRACER_PFTRACERWRAPPER_HPP_
