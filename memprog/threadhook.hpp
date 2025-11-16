#ifndef OSPREY_MEMPROG_THREADHOOK_HPP_
#define OSPREY_MEMPROG_THREADHOOK_HPP_

#include <pthread.h>
#include <unistd.h>

#include <iostream>
#include <cstdint>

namespace osprey::memprog {
	std::uint32_t getoid(std::uint32_t tid);

	int pthread_create_origin(
		pthread_t* thread, const pthread_attr_t* attr, void* (*start_routine)(void*), void* arg
	) noexcept;

	int set_thread_affinity_cpuid(std::uint32_t tid, std::uint32_t cpuid);

	std::uint32_t get_thread_affinity_cpuid(std::uint32_t tid);
}

#endif // OSPREY_MEMPROG_THREADHOOK_HPP_
