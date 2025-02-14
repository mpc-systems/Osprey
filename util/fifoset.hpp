#ifndef OSPREY_UTIL_FIFOSET_HPP
#define OSPREY_UTIL_FIFOSET_HPP
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <queue>

namespace osprey::util {
    template <typename T>
    class FIFOSet {
    public:
        FIFOSet() = default;
        ~FIFOSet() = default;

        void push(const T& value) {
            typename std::pair<typename std::map<T, std::size_t>::iterator, bool> result =
                this->set_.insert({value, 1});
            if (!result.second) {
                result.first->second++;
            }
            this->queue_.push(result.first->first);
        }

        T pop() {
            this->skip_duplicates();
            std::reference_wrapper<const T> value = this->queue_.front();
            this->queue_.pop();
            typename std::map<T, std::size_t>::iterator it = this->set_.find(value);
            if (it == this->set_.end() || it->second != 1) {
                throw std::runtime_error("FIFOSet has invalid value");
            }
            this->set_.erase(it);
            return value;
        }

        T front() const {
            this->skip_duplicates();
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
            return this->set_.size();
        }

        void clear() {
            this->queue_ = std::queue<std::reference_wrapper<const T>>();
            this->set_.clear();
        }

    private:
        std::map<T, std::size_t> set_;
        std::queue<std::reference_wrapper<const T>> queue_;

        void skip_duplicates() {
            while (this->size() > 0) {
                std::reference_wrapper<const T> value = this->queue_.front();
                typename std::map<T, std::size_t>::iterator it = this->set_.find(value);
                if (it != this->set_.end()) {
                    if (it->second == 0) {
                        throw std::runtime_error("FIFOSet has invalid count");
                    }
                    if (it->second == 1) {
                        return;
                    }
                    it->second--;
                    this->queue_.pop();
                    continue;
                }
                throw std::runtime_error("FIFOSet has invalid value");
            }
            throw std::out_of_range("FIFOSet is empty");
        }
    };
}

#endif // OSPREY_UTIL_FIFOSET_HPP
