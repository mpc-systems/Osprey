#ifndef OSPREY_UTIL_FIFOSET_HPP
#define OSPREY_UTIL_FIFOSET_HPP
#include <functional>
#include <iostream>
#include <iterator>
#include <queue>
#include <set>

namespace osprey::util {
    template <typename T>
    class FIFOSet {
    public:
        FIFOSet() = default;
        ~FIFOSet() = default;

        void push(const T& value) {
            std::pair<typename std::set<T>::iterator, bool> result = this->set_.insert(value);
            if (result.second) {
                this->queue_.push(*(result.first));
            }
        }

        T pop() {
            if (this->size() == 0) {
                throw std::out_of_range("FIFOSet is empty");
            }
            std::reference_wrapper<const T> value = this->queue_.front();
            this->queue_.pop();
            if (this->set_.erase(value) != 1) {
                throw std::runtime_error("Element not found in set");
            }
            return value;
        }

        T front() const {
            if (this->size() == 0) {
                throw std::out_of_range("FIFOSet is empty");
            }
            return this->queue_.front();
        }

        template <typename Iterator>
        void insert(Iterator first, Iterator last) {
            std::size_t count = 0;
            for (Iterator it = first; it != last; ++it) {
                this->push(*it);
                count += 1;
            }
        }

        bool contains(const T& value) const {
            return this->set_.find(value) != this->set_.end();
        }

        std::size_t size() const {
            std::size_t queue_size = this->queue_.size();
            std::size_t set_size = this->set_.size();
            if (queue_size != set_size) {
                throw std::runtime_error("Queue and set sizes do not match");
            }
            return queue_size;
        }

        void clear() {
            this->queue_ = std::queue<std::reference_wrapper<const T>>();
            this->set_.clear();
        }

    private:
        std::set<T> set_;
        std::queue<std::reference_wrapper<const T>> queue_;
    };
}

#endif // OSPREY_UTIL_FIFOSET_HPP
