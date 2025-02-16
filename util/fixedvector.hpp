#ifndef OSPREY_UTIL_FIXEDVECTOR_HPP_
#define OSPREY_UTIL_FIXEDVECTOR_HPP_

#include <array>
#include <atomic>
#include <initializer_list>
#include <stdexcept>

namespace osprey::util {
    template <typename T, std::size_t N>
    class FixedVector {
    private:
        alignas(T) std::array<std::byte, sizeof(T) * N> data_;
        std::atomic<std::size_t> size_ = 0;

        T* get_element(std::size_t index) {
            return reinterpret_cast<T*>(data_.data()) + index;
        }

    public:
        FixedVector() = default;

        FixedVector(std::initializer_list<T> init) {
            if (init.size() > N) {
                throw std::out_of_range("Initializer list size exceeds fixed vector capacity.");
            }
            for (const auto& elem : init) {
                new (get_element(size_++)) T(elem);
            }
        }

        ~FixedVector() {
            clear();
        }

        void push_back(const T& value) {
            std::size_t current_size = size_.load();
            if (current_size >= N) {
                throw std::out_of_range("FixedVector is full.");
            }
            new (get_element(current_size)) T(value);
            size_.fetch_add(1);
        }

        void pop_back() {
            if (size_ == 0) {
                throw std::out_of_range("FixedVector is empty.");
            }
            get_element(size_ - 1)->~T();
            size_.fetch_sub(1);
        }

        T& operator[](std::size_t index) {
            if (index >= size_) {
                throw std::out_of_range("Index out of range.");
            }
            return *get_element(index);
        }

        const T& operator[](std::size_t index) const {
            if (index >= size_) {
                throw std::out_of_range("Index out of range.");
            }
            return *get_element(index);
        }

        T* data() {
            return reinterpret_cast<T*>(data_.data());
        }
        const T* data() const {
            return reinterpret_cast<const T*>(data_.data());
        }

        std::size_t size() const {
            return size_.load();
        }
        std::size_t capacity() const {
            return N;
        }
        bool empty() const {
            return size_.load() == 0;
        }
        void clear() {
            size_.store(0);
        }
    };

}

#endif // OSPREY_UTIL_FIXEDVECTOR_HPP_
