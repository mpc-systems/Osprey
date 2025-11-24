#include "memprog/threadhook.hpp"

#include <dlfcn.h>

#include <atomic>
#include <unordered_map>

#include "memprog/watcher.hpp"
#include "lib/environment.hpp"

namespace osprey::memprog {
	static std::atomic<std::uint32_t> thread_counter = 1;
	static std::unordered_map<std::uint32_t, std::uint32_t> osprey_ids = {{gettid(), 0}};

	std::uint32_t getoid(std::uint32_t tid) {
		return osprey_ids[tid];
	}

	int set_thread_affinity_cpuid(std::uint32_t tid, std::uint32_t cpuid) {
		cpu_set_t cpuset;
		CPU_ZERO(&cpuset);
		CPU_SET(cpuid, &cpuset);

		return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
	}

	std::uint32_t get_thread_affinity_cpuid(std::uint32_t tid) {
		cpu_set_t cpuset;
		CPU_ZERO(&cpuset);
		if (sched_getaffinity(tid, sizeof(cpu_set_t), &cpuset) != 0) {
			std::cerr << "Warning: failed to get CPU affinity for thread ID " << tid << std::endl;
			return UINT32_MAX;
		}

		for (std::uint32_t cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
			if (CPU_ISSET(cpu, &cpuset)) {
				return cpu;
			}
		}

		return UINT32_MAX;
	}

	// Declare a pointer to the real pthread_create function
	static int (*real_pthread_create)(pthread_t*, const pthread_attr_t*, void* (*) (void*), void*) = nullptr;

	struct hooked_arg {
		void* (*start_routine)(void*);
		void* arg;
	};

	void* hooked_start_routine(void* hooked_arg) {
		void* (*start_routine)(void*) = ((struct hooked_arg*) hooked_arg)->start_routine;
		void* arg = ((struct hooked_arg*) hooked_arg)->arg;
		std::uint32_t tid = gettid();

		delete (struct hooked_arg*) hooked_arg;

		osprey::memprog::osprey_ids[tid] = osprey::memprog::thread_counter.fetch_add(1);
		std::uint32_t ncpu = std::thread::hardware_concurrency();
		std::uint32_t cpuid =
			(osprey::memprog::getoid(tid) * 2 + (int)lib::Environment::get().is_speculative_mode()) % ncpu + (ncpu / 2);
		if (set_thread_affinity_cpuid(tid, cpuid) != 0) {
			std::cerr << "Warning: failed to set CPU affinity for thread ID " << tid << std::endl;
		}
		bootstrap_thread(tid);

		// Print the thread ID and call the real start routine
		std::cout << "Thread ID " << tid << " bind to cpu " << cpuid << std::endl;
		return start_routine(arg);
	}

	int pthread_create_origin(
		pthread_t* thread, const pthread_attr_t* attr, void* (*start_routine)(void*), void* arg
	) noexcept {
		if (!real_pthread_create) {
			real_pthread_create = (int (*)(pthread_t*, const pthread_attr_t*, void* (*) (void*), void*)
			) dlsym(RTLD_NEXT, "pthread_create");
			if (!real_pthread_create) {
				// If dlsym fails, print an error and return failure
				std::cerr << "Error: unable to find real pthread_create" << std::endl;
				return -1;
			}
		}

		return real_pthread_create(thread, attr, start_routine, arg);
	}
}

// Custom pthread_create function
int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start_routine)(void*), void* arg) noexcept {
	struct osprey::memprog::hooked_arg* hooked_arg = new struct osprey::memprog::hooked_arg;
	hooked_arg->start_routine = start_routine;
	hooked_arg->arg = arg;

	return osprey::memprog::pthread_create_origin(
		thread, attr, osprey::memprog::hooked_start_routine, (void*) hooked_arg
	);
}
