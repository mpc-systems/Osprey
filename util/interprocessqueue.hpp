#ifndef OSPREY_UTIL_INTERPROCESSQUEUE_HPP
#define OSPREY_UTIL_INTERPROCESSQUEUE_HPP

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace osprey::util {
    constexpr std::string QUEUE_NAME = "/shared_queue";

    template <typename T, size_t QUEUE_SIZE = 1024 * 1024>
    class InterProcessQueue {
    private:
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

        // shm only
        const std::string shm_name = QUEUE_NAME + "_shm";

        // reg file only
        std::atomic<bool> flushing = false;
        std::atomic<bool> loading = false;

        void flush_file_buffer() {
            if (!is_shm && queue_data->size.load() > 0) {
                std::size_t total_bytes = queue_data->size.load() * sizeof(T);
                std::size_t written_bytes = 0;
                while (written_bytes < total_bytes) {
                    ssize_t rv = write(
                        this->fd,
                        reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(queue_data->data) + written_bytes),
                        total_bytes - written_bytes);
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
            }
        }

        void load_file_buffer() {
            if (!is_shm && queue_data->size.load() == 0) {
                std::size_t total_bytes = QUEUE_SIZE * sizeof(T);
                std::size_t read_bytes = 0;
                while (read_bytes < total_bytes) {
                    ssize_t rv =
                        read(this->fd,
                             reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(queue_data->data) + read_bytes),
                             total_bytes - read_bytes);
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
            }
        }

    public:
        InterProcessQueue(int fd) : fd(fd) {
            shm_unlink(shm_name.c_str());

            int flags = fcntl(fd, F_GETFL);
            is_shm = (flags & O_ACCMODE) == O_RDWR;

            if (is_shm) {
                ftruncate(fd, sizeof(QueueData));
                queue_data =
                    static_cast<QueueData*>(mmap(0, sizeof(QueueData), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
                queue_data->head = 0;
                queue_data->tail = 0;
                queue_data->size.store(0);
            } else {
                queue_data = new QueueData();
                queue_data->head = 0;
                queue_data->tail = 0;
                queue_data->size.store(0);

                if ((flags & O_ACCMODE) == O_RDONLY) {
                    if (!loading.exchange(true)) {
                        std::thread([this] {
                            load_file_buffer();
                            loading = false;
                        }).detach();
                    }
                }
            }
        }

        ~InterProcessQueue() {
        }

        void deconstruct() {
            flush_file_buffer();
            if (is_shm) {
                munmap(queue_data, sizeof(QueueData));
                shm_unlink(shm_name.c_str());
            } else {
                delete queue_data;
            }
        }

        void push(const T& value) {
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
                        std::thread([this] {
                            flush_file_buffer();
                            flushing = false;
                        }).detach();
                    }
                }
            }
        }

        void pop() {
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
                        std::thread([this] {
                            load_file_buffer();
                            loading = false;
                        }).detach();
                    }
                }
            }
        }

        T front() const {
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
            if (is_shm) {
                bool is_empty = (this->size() == 0);
                return is_empty;
            } else {
                return this->size() == 0;
            }
        }

        size_t size() const {
            if (is_shm) {
                return queue_data->size.load();
            } else {
                return flushing ? this->capacity() : (loading ? 0 : queue_data->size.load());
            }
        }

        void pause() {
            queue_data->pause.store(true);
        }

        void unpause() {
            queue_data->pause.store(false);
        }

        bool paused() {
            return queue_data->pause.load();
        }

        constexpr size_t capacity() const {
            return QUEUE_SIZE;
        }
    };
}
#endif // OSPREY_UTIL_INTERPROCESSQUEUE_HPP
