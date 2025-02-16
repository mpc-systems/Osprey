#ifndef OSPREY_UTIL_SPSCQUEUE_HPP
#define OSPREY_UTIL_SPSCQUEUE_HPP

#include <atomic>
#include <memory>
#include <stdexcept>

namespace osprey::util {
    template <typename T>
    class SPSCQueue {
    private:
        struct Node {
            std::unique_ptr<T> data;
            std::atomic<Node*> next;
            Node() : next(nullptr) {
            }
        };

        std::atomic<Node*> head;
        std::atomic<Node*> tail;
        std::atomic<size_t> count;

    public:
        SPSCQueue() : count(0) {
            Node* dummy = new Node();
            head.store(dummy, std::memory_order_relaxed);
            tail.store(dummy, std::memory_order_relaxed);
        }

        ~SPSCQueue() {
            while (Node* node = head.load()) {
                head.store(node->next.load());
                delete node;
            }
        }

        void push(T value) {
            Node* newNode = new Node();
            newNode->data = std::make_unique<T>(std::move(value));
            Node* oldTail = tail.load(std::memory_order_relaxed);
            oldTail->next.store(newNode, std::memory_order_release);
            tail.store(newNode, std::memory_order_relaxed);
            count.fetch_add(1, std::memory_order_relaxed);
        }

        T pop() {
            Node* oldHead = head.load(std::memory_order_relaxed);
            Node* next = oldHead->next.load(std::memory_order_acquire);
            if (!next) {
                throw std::runtime_error("Queue is empty");
            }
            T result = std::move(*next->data);
            head.store(next, std::memory_order_relaxed);
            delete oldHead;
            count.fetch_sub(1, std::memory_order_relaxed);
            return result;
        }

        T front() {
            Node* next = head.load(std::memory_order_relaxed)->next.load(std::memory_order_acquire);
            if (!next) {
                throw std::runtime_error("Queue is empty");
            }
            return *next->data;
        }

        size_t size() const {
            return count.load(std::memory_order_relaxed);
        }

        bool empty() const {
            return size() == 0;
        }
    };
}

#endif
