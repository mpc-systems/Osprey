#ifndef OSPREY_UTIL_FIFOSET_HPP
#define OSPREY_UTIL_FIFOSET_HPP
#include <list>
#include <optional>
#include <stdexcept>
#include <unordered_map>

#include "util/streamstats.hpp"

namespace osprey::util {
	template <typename T>
	class FIFOSet {
	public:
		FIFOSet(std::string name = "<anonymous>")
			: push_latencies(name + "::push", true), pop_latencies(name + "::pop", true){};
		~FIFOSet() = default;

		void push(const T& value) {
			push_latencies.start_event();
			auto it = map_.find(value);
			if (it != map_.end()) {
				// Move to back
				list_.erase(it->second);
			}
			list_.push_back(value);
			map_[value] = std::prev(list_.end());
			push_latencies.finish_event();
		}

		T pop() {
			if (list_.empty()) {
				throw std::out_of_range("FIFOSet is empty");
			}
			pop_latencies.start_event();
			T value = list_.front();
			map_.erase(value);
			list_.pop_front();
			pop_latencies.finish_event();
			return value;
		}

		T front() const {
			if (list_.empty()) {
				throw std::out_of_range("FIFOSet is empty");
			}
			return list_.front();
		}

		template <typename Iterator>
		void insert(Iterator first, Iterator last) {
			for (auto it = first; it != last; ++it) {
				push(*it);
			}
		}

		bool contains(const T& value) const {
			return map_.find(value) != map_.end();
		}

		std::size_t size() const {
			return list_.size();
		}

		void clear() {
			list_.clear();
			map_.clear();
		}

	private:
		std::list<T> list_;
		std::unordered_map<T, typename std::list<T>::iterator> map_;

		DisjointLatencyStreamStats push_latencies;
		DisjointLatencyStreamStats pop_latencies;
	};
}

#endif // OSPREY_UTIL_FIFOSET_HPP
