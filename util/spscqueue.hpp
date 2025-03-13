#ifndef OSPREY_UTIL_SPSCQUEUE_HPP
#define OSPREY_UTIL_SPSCQUEUE_HPP

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace osprey::util {
    template <typename T, size_t BATCH_SIZE = 1024>
    class SPSCQueue {
    private:
        struct Node {
            std::atomic<Node*> next{nullptr};
            bool has_value{false};
            alignas(T) char data[sizeof(T)];
        };

        // Main queue pointers
        std::atomic<Node*> head;
        std::atomic<Node*> tail;

        // Freelist pointers (SPSC model)
        std::atomic<Node*> usingFreeList;
        std::atomic<Node*> preparingFreeList;

        std::atomic<size_t> count;

        void bulkAllocateNodes() {
            Node* newNodes = static_cast<Node*>(::operator new(sizeof(Node) * BATCH_SIZE));
            std::memset(newNodes, 0, sizeof(Node) * BATCH_SIZE);

            // Link new nodes
            for (size_t i = 0; i < BATCH_SIZE - 1; ++i) {
                newNodes[i].next.store(&newNodes[i + 1], std::memory_order_relaxed);
            }

            // Add to freelist
            Node* lastNode = &newNodes[BATCH_SIZE - 1];
            lastNode->next.store(usingFreeList.load(std::memory_order_relaxed), std::memory_order_relaxed);
            usingFreeList.store(&newNodes[0], std::memory_order_release);
        }

        Node* acquireNode() {
            Node* node = usingFreeList.load(std::memory_order_acquire);
            if (node) {
                usingFreeList.store(node->next.load(std::memory_order_relaxed), std::memory_order_relaxed);
                return node;
            }

            // Try to steal from preparing list, if not, bulk allocate
            Node* preparingFreeHead = preparingFreeList.exchange(nullptr, std::memory_order_acquire);
            if (preparingFreeHead) {
                usingFreeList.store(preparingFreeHead, std::memory_order_release);
            } else {
                bulkAllocateNodes();
            }

            node = usingFreeList.load(std::memory_order_acquire);
            if (node) {
                usingFreeList.store(node->next.load(std::memory_order_relaxed), std::memory_order_relaxed);
            }
            return node;
        }

        void releaseNode(Node* node) noexcept {
            Node* preparingFreeHead = preparingFreeList.load(std::memory_order_relaxed);
            if (preparingFreeHead) {
                node->next.store(preparingFreeHead, std::memory_order_relaxed);
                if (preparingFreeList.compare_exchange_weak(preparingFreeHead, node, std::memory_order_release,
                                                            std::memory_order_relaxed)) {
                    return;
                }
            }
            node->next.store(nullptr, std::memory_order_relaxed);
            preparingFreeList.store(node, std::memory_order_release);
        }

    public:
        SPSCQueue() : count(0) {
            Node* dummy = static_cast<Node*>(::operator new(sizeof(Node)));
            std::memset(dummy, 0, sizeof(Node));
            head.store(dummy, std::memory_order_relaxed);
            tail.store(dummy, std::memory_order_relaxed);
            usingFreeList.store(nullptr, std::memory_order_relaxed);
            preparingFreeList.store(nullptr, std::memory_order_relaxed);
        }

        ~SPSCQueue() {
            // Cleanup main queue
            Node* curr = head.load(std::memory_order_relaxed);
            while (curr != tail.load(std::memory_order_relaxed)) {
                Node* next = curr->next.load(std::memory_order_relaxed);
                if (curr->has_value)
                    reinterpret_cast<T*>(&curr->data)->~T();
                ::operator delete(curr);
                curr = next;
            }
        }

        void push(const T& value) {
            Node* newNode = acquireNode();
            new (&newNode->data) T(value);
            newNode->has_value = true;

            Node* oldTail = tail.load(std::memory_order_relaxed);
            oldTail->next.store(newNode, std::memory_order_release);
            tail.store(newNode, std::memory_order_release);
            count.fetch_add(1, std::memory_order_relaxed);
        }

        T pop() {
            Node* oldHead = head.load(std::memory_order_acquire);
            Node* next = oldHead->next.load(std::memory_order_acquire);

            if (!next)
                throw std::runtime_error("Queue is empty");

            T value = std::move(*reinterpret_cast<T*>(&next->data));
            head.store(next, std::memory_order_release);

            if (oldHead->has_value) {
                reinterpret_cast<T*>(&oldHead->data)->~T();
                oldHead->has_value = false;
            }
            releaseNode(oldHead);

            count.fetch_sub(1, std::memory_order_relaxed);
            return value;
        }

        T front() {
            Node* currentHead = head.load(std::memory_order_acquire);
            Node* next = currentHead->next.load(std::memory_order_acquire);
            if (!next)
                throw std::runtime_error("Queue is empty");
            return *reinterpret_cast<T*>(&next->data);
        }

        size_t size() const {
            return count.load(std::memory_order_relaxed);
        }

        bool empty() const {
            return size() == 0;
        }
    };

    template <typename T, size_t Capacity = 1024 * 256>
    class SPSCQueueFixed {
    public:
        SPSCQueueFixed() : head_(0), tail_(0), producer_waiting_(false) {
        }

        ~SPSCQueueFixed() {
            while (!empty()) {
                pop();
            }
        }

        void push(const T& value) {
            maybe_wait();
            new (&buffer_[tail_.load(std::memory_order_relaxed)]) T(value);
            tail_.store((tail_.load(std::memory_order_relaxed) + 1) % Capacity, std::memory_order_release);
        }

        T pop() {
            if (empty())
                throw std::runtime_error("Queue is empty");
            size_t head_index = head_.load(std::memory_order_relaxed);
            T value = std::move(*reinterpret_cast<T*>(&buffer_[head_index]));
            reinterpret_cast<T*>(&buffer_[head_index])->~T();
            head_.store((head_index + 1) % Capacity, std::memory_order_release);
            maybe_wake();
            return value;
        }

        T front() {
            if (empty())
                throw std::runtime_error("Queue is empty");
            return *reinterpret_cast<T*>(&buffer_[head_.load(std::memory_order_acquire)]);
        }

        size_t size() const {
            size_t head = head_.load(std::memory_order_acquire);
            size_t tail = tail_.load(std::memory_order_acquire);
            return (tail >= head) ? (tail - head) : (Capacity - head + tail);
        }

        bool empty() const {
            return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_relaxed);
        }

    private:
        void maybe_wait() {
            while ((tail_.load(std::memory_order_relaxed) + 1) % Capacity == head_.load(std::memory_order_acquire)) {
                producer_waiting_.store(true, std::memory_order_relaxed);
                std::unique_lock<std::mutex> lock(mutex_);
                cond_producer_.wait(lock);
                producer_waiting_.store(false, std::memory_order_relaxed);
                std::cerr << "Woke up" << std::endl;
            }
        }

        void maybe_wake() {
            if (producer_waiting_.load(std::memory_order_relaxed) && size() <= Capacity / 2) {
                cond_producer_.notify_one();
            }
        }

        typename std::aligned_storage<sizeof(T), alignof(T)>::type buffer_[Capacity];
        std::atomic<size_t> head_;
        std::atomic<size_t> tail_;
        std::atomic<bool> producer_waiting_;
        mutable std::mutex mutex_;
        std::condition_variable cond_producer_;
    };

}
#endif
