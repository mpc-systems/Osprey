#ifndef OSPREY_UTIL_SPSCQUEUE_HPP
#define OSPREY_UTIL_SPSCQUEUE_HPP

#include <atomic>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>

namespace osprey::util {
    template <typename T, size_t BATCH_SIZE = 64>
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
        std::atomic<Node*> freeHead;  // Consumer (pop) side
        std::atomic<Node*> freeTail;  // Producer (push) side
        
        std::atomic<size_t> count;

        void bulkAllocateNodes() {
            Node* newNodes = static_cast<Node*>(::operator new(sizeof(Node) * BATCH_SIZE));
            std::memset(newNodes, 0, sizeof(Node) * BATCH_SIZE);

            // Link new nodes
            for (size_t i = 0; i < BATCH_SIZE - 1; ++i) {
                newNodes[i].next.store(&newNodes[i + 1], std::memory_order_relaxed);
            }

            // Add to freelist (consumer side)
            Node* lastNode = &newNodes[BATCH_SIZE - 1];
            lastNode->next.store(freeHead.load(std::memory_order_relaxed), std::memory_order_relaxed);
            freeHead.store(&newNodes[0], std::memory_order_release);
        }

        Node* acquireNode() {
            // Consumer (pop) side
            Node* node = freeHead.load(std::memory_order_acquire);
            if (node) {
                freeHead.store(node->next.load(std::memory_order_relaxed), std::memory_order_relaxed);
                return node;
            }

            // Try to steal from producer's list
            Node* tail = freeTail.exchange(nullptr, std::memory_order_acquire);
            if (tail) {
                // Reverse link order
                Node* prev = nullptr;
                while (tail) {
                    Node* next = tail->next.load(std::memory_order_relaxed);
                    tail->next.store(prev, std::memory_order_relaxed);
                    prev = tail;
                    tail = next;
                }
                freeHead.store(prev, std::memory_order_release);
                return acquireNode();  // Recursive but guaranteed to succeed
            }

            bulkAllocateNodes();
            return acquireNode();
        }

        void releaseNode(Node* node) noexcept {
            // Producer (push) side
            node->next.store(nullptr, std::memory_order_relaxed);
            
            Node* oldTail = freeTail.load(std::memory_order_relaxed);
            if (oldTail) {
                oldTail->next.store(node, std::memory_order_relaxed);
            } else {
                freeHead.store(node, std::memory_order_release);  // Update consumer visible head
            }
            freeTail.store(node, std::memory_order_release);
        }

    public:
        SPSCQueue() : count(0) {
            Node* dummy = static_cast<Node*>(::operator new(sizeof(Node)));
            std::memset(dummy, 0, sizeof(Node));
            head.store(dummy, std::memory_order_relaxed);
            tail.store(dummy, std::memory_order_relaxed);
            freeHead.store(nullptr, std::memory_order_relaxed);
            freeTail.store(nullptr, std::memory_order_relaxed);
        }

        ~SPSCQueue() {
            // Cleanup main queue
            Node* curr = head.load(std::memory_order_relaxed);
            while (curr) {
                Node* next = curr->next.load(std::memory_order_relaxed);
                if (curr->has_value)
                    reinterpret_cast<T*>(&curr->data)->~T();
                ::operator delete(curr);
                curr = next;
            }

            // Cleanup freelist
            curr = freeHead.load(std::memory_order_relaxed);
            while (curr) {
                Node* next = curr->next.load(std::memory_order_relaxed);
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
            
            // Recycle node through producer's freelist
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
}
#endif
