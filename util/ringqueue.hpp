#ifndef OSPREY_UTIL_RINGQUEUE_HPP_
#define OSPREY_UTIL_RINGQUEUE_HPP_

#include <vector>

namespace osprey::util {
    template <typename T>
    class RingQueue {
    public:
        RingQueue(std::size_t capacity, T default_value)
            : capacity_(capacity), index_(0), data_(std::vector<T>(capacity, default_value)) {
        }

        ~RingQueue() {
        }

        RingQueue(const RingQueue& other) = delete;

        RingQueue& operator=(const RingQueue& other) = delete;

        void push(const T& value) {
            this->data_[this->index_] = value;
            this->index_ = (this->index_ + 1) % this->capacity_;
        }

        void push(T&& value) {
            this->data_[this->index_] = std::move(value);
            this->index_ = (this->index_ + 1) % this->capacity_;
        }

        T& operator[](std::size_t index) {
            if (index >= this->capacity_) {
                throw std::out_of_range("Index out of range");
            }
            return this->data_[(this->index_ + index) % this->capacity_];
        }

        const T& operator[](std::size_t index) const {
            if (index >= this->capacity_) {
                throw std::out_of_range("Index out of range");
            }
            return this->data_[(this->index_ + index) % this->capacity_];
        }

        std::size_t capacity() const {
            return this->capacity_;
        }

    private:
        std::size_t capacity_;
        std::size_t index_;
        std::vector<T> data_;
    };
}

#endif // OSPREY_UTIL_RINGQUEUE_HPP_
