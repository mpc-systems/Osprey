#include "memprog/threadhook.hpp"

#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <iostream>
#include <unordered_map>

#include "memprog/watcher.hpp"

namespace osprey::memprog {
	static std::atomic<std::uint32_t> thread_counter = 1;
	static std::unordered_map<std::uint32_t, std::uint32_t> osprey_ids = {{gettid(), 0}};

	std::uint32_t getoid(std::uint32_t tid) {
		return osprey_ids[tid];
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
		bootstrap_thread(tid);

		// Print the thread ID and call the real start routine
		std::cout << "Thread ID: " << tid << std::endl;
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

	// Initialize the real pthread_create function using dlsym
	if (!osprey::memprog::real_pthread_create) {
		osprey::memprog::real_pthread_create =
			(int (*)(pthread_t*, const pthread_attr_t*, void* (*) (void*), void*)) dlsym(RTLD_NEXT, "pthread_create");
		if (!osprey::memprog::real_pthread_create) {
			// If dlsym fails, print an error and return failure
			std::cerr << "Error: unable to find real pthread_create" << std::endl;
			return -1;
		}
	}

	return osprey::memprog::real_pthread_create(
		thread, attr, osprey::memprog::hooked_start_routine, (void*) hooked_arg
	);
}
