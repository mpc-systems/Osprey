#ifndef OSPREY_UTIL_INTERPROCESSQUEUE_HPP
#define OSPREY_UTIL_INTERPROCESSQUEUE_HPP

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include "memprog/threadhook.hpp"

namespace osprey::util {

	template <typename T, bool producer, size_t QUEUE_SIZE = 1024 * 1024 * 8>
	class InterProcessQueue {
	private:
		const std::string QUEUE_NAME_BASE = std::string(std::getenv("OSPREY_TRACE_FILEBASE"));

		struct QueueData {
			size_t head;
			size_t tail;
			std::atomic<size_t> size;
			std::atomic<bool> pause;
			typename std::aligned_storage<sizeof(T), alignof(T)>::type data[QUEUE_SIZE];
		};

		int fd;
		QueueData* queue_data;
		bool is_shm;
		bool is_valid;
		std::string file_name;

		// reg file only
		std::atomic<bool> flushing = false;
		std::atomic<bool> loading = false;

		static void* thread_flush_file_buffer(void* arg) {
			static_cast<InterProcessQueue*>(arg)->flush_file_buffer();
			return nullptr;
		}

		static void* thread_load_file_buffer(void* arg) {
			static_cast<InterProcessQueue*>(arg)->load_file_buffer();
			return nullptr;
		}

		void flush_file_buffer() {
			if (!is_shm && queue_data->size.load() > 0) {
				std::size_t total_bytes = queue_data->size.load() * sizeof(T);
				std::size_t written_bytes = 0;
				while (written_bytes < total_bytes) {
					ssize_t rv = write(
						this->fd,
						reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(queue_data->data) + written_bytes),
						total_bytes - written_bytes
					);
					if (rv < 0) {
						if (errno != EAGAIN) {
							getpid();
							throw std::system_error(errno, std::generic_category(), "write");
						}
					} else {
						written_bytes += rv;
					}
				}

				queue_data->head = 0;
				queue_data->tail = 0;
				queue_data->size.store(0);
				queue_data->pause.store(false);

				this->flushing = false;
			}
		}

		void load_file_buffer() {
			if (!is_shm && queue_data->size.load() == 0) {
				std::size_t total_bytes = QUEUE_SIZE * sizeof(T);
				std::size_t read_bytes = 0;
				while (read_bytes < total_bytes) {
					ssize_t rv = read(
						this->fd,
						reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(queue_data->data) + read_bytes),
						total_bytes - read_bytes
					);
					if (rv < 0) {
						if (errno != EAGAIN) {
							throw std::system_error(errno, std::generic_category(), "read");
						}
					} else if (rv == 0) {
						std::cerr << "EOF" << std::endl;
						break;
					} else {
						read_bytes += rv;
					}
				}

				if (read_bytes % sizeof(T) != 0) {
					throw std::runtime_error("Invalid data in file");
				}

				queue_data->tail = 0;
				queue_data->head = 0;
				queue_data->size.store(read_bytes / sizeof(T));
				queue_data->pause.store(false);

				this->loading = false;
			}
		}

	public:
		InterProcessQueue(std::uint32_t oid) {
			is_shm = (std::getenv("OSPREY_USE_SHM") != nullptr);
			is_valid = true;

			int oflag = O_RDWR;
			if constexpr (producer) {
				oflag |= O_CREAT;
			}

			if (is_shm) {
				if constexpr (producer) {
					shm_unlink(file_name.c_str());
				}
				file_name = "/" + QUEUE_NAME_BASE + "_shm_" + std::to_string(oid);
				if ((fd = shm_open(file_name.c_str(), oflag, 0666)) < 0) {
					this->is_valid = false;
					return;
				}

				ftruncate(fd, sizeof(QueueData));
				queue_data =
					static_cast<QueueData*>(mmap(0, sizeof(QueueData), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
				if constexpr (producer) {
					queue_data->head = 0;
					queue_data->tail = 0;
					queue_data->size.store(0);
				}
			} else {
				file_name = QUEUE_NAME_BASE + "_file_" + std::to_string(oid);
				if ((fd = open(file_name.c_str(), oflag, 0666)) < 0) {
					this->is_valid = false;
					return;
				}
				std::cerr << "fd: " << fd << std::endl;
				queue_data = new QueueData();
				queue_data->head = 0;
				queue_data->tail = 0;
				queue_data->size.store(0);

				if constexpr (!producer) {
					if (!loading.exchange(true)) {
						pthread_t load_thread;
						memprog::pthread_create_origin(
							&load_thread, nullptr, &InterProcessQueue::thread_load_file_buffer, this
						);
						pthread_detach(load_thread);
					}
				}
			}
			std::cerr << "Setup queue " << file_name << " with fd " << fd << " and mapped address from 0x" << std::hex
					  << reinterpret_cast<std::uintptr_t>(queue_data) << " to 0x"
					  << reinterpret_cast<std::uintptr_t>(queue_data) + sizeof(QueueData) << std::dec << std::endl;
		}

		~InterProcessQueue() {
		}

		void deconstruct() {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			flush_file_buffer();
			if (is_shm) {
				munmap(queue_data, sizeof(QueueData));
				shm_unlink(file_name.c_str());
			} else {
				delete queue_data;
			}
			close(fd);
		}

		void push(const T& value) {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			if (is_shm) {
				if (this->size() >= QUEUE_SIZE) {
					throw std::runtime_error("Queue is full");
				}
				new (&queue_data->data[queue_data->tail]) T(value);
				queue_data->tail = (queue_data->tail + 1) % QUEUE_SIZE;
				queue_data->size.fetch_add(1);
			} else {
				if (this->size() >= this->capacity()) {
					throw std::runtime_error("Queue is full");
				}

				new (&queue_data->data[queue_data->tail]) T(value);
				queue_data->tail = (queue_data->tail + 1) % QUEUE_SIZE;
				queue_data->size.fetch_add(1);

				if (this->size() == QUEUE_SIZE) {
					if (!flushing.exchange(true)) {
						pthread_t flush_thread;
						memprog::pthread_create_origin(
							&flush_thread, nullptr, &InterProcessQueue::thread_flush_file_buffer, this
						);
						pthread_detach(flush_thread);
					}
				}
			}
		}

		void pop() {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			if (is_shm) {
				if (this->size() == 0) {
					throw std::runtime_error("Queue is empty");
				}
				T& obj = *reinterpret_cast<T*>(&queue_data->data[queue_data->head]);
				obj.~T();
				queue_data->head = (queue_data->head + 1) % QUEUE_SIZE;
				queue_data->size.fetch_sub(1);
			} else {
				if (this->size() == 0) {
					throw std::runtime_error("Queue is empty");
				}
				T& obj = *reinterpret_cast<T*>(&queue_data->data[queue_data->head]);
				obj.~T();
				queue_data->head = (queue_data->head + 1) % QUEUE_SIZE;
				queue_data->size.fetch_sub(1);

				if (queue_data->size.load() == 0) {
					if (!loading.exchange(true)) {
						pthread_t load_thread;
						memprog::pthread_create_origin(
							&load_thread, nullptr, &InterProcessQueue::thread_load_file_buffer, this
						);
						pthread_detach(load_thread);
					}
				}
			}
		}

		T front() const {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			if (is_shm) {
				if (this->size() == 0) {
					throw std::runtime_error("Queue is empty");
				}
				T& obj = *reinterpret_cast<T*>(&queue_data->data[queue_data->head]);
				T result = obj;
				return result;
			} else {
				if (this->size() == 0) {
					throw std::runtime_error("Queue is empty");
				}
				return *reinterpret_cast<T*>(&queue_data->data[queue_data->head]);
			}
		}

		bool empty() const {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			if (is_shm) {
				bool is_empty = (this->size() == 0);
				return is_empty;
			} else {
				return this->size() == 0;
			}
		}

		size_t size() const {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			if (is_shm) {
				return queue_data->size.load();
			} else {
				return flushing ? this->capacity() : (loading ? 0 : queue_data->size.load());
			}
		}

		void pause() {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			queue_data->pause.store(true);
		}

		void unpause() {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			queue_data->pause.store(false);
		}

		bool paused() {
			if (!is_valid) {
				throw std::runtime_error("Queue is invalid");
			}

			return queue_data->pause.load();
		}

		constexpr size_t capacity() const {
			return QUEUE_SIZE;
		}

		bool valid() const {
			return is_valid;
		}
	};
}
#endif // OSPREY_UTIL_INTERPROCESSQUEUE_HPP
