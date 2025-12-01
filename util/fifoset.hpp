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
		FIFOSet() = default;
		~FIFOSet() = default;

		void push(const T& value) {
			auto it = map_.find(value);
			if (it != map_.end()) {
				// Move to back
				list_.erase(it->second);
			}
			list_.push_back(value);
			map_[value] = std::prev(list_.end());
		}

		T pop() {
			if (list_.empty()) {
				throw std::out_of_range("FIFOSet is empty");
			}
			T value = list_.front();
			map_.erase(value);
			list_.pop_front();
			return value;
		}

		T front() const {
			if (list_.empty()) {
				throw std::out_of_range("FIFOSet is empty");
			}
			return list_.front();
		}

		bool pop_if(T& value, const std::function<bool(const T&)>& predicate) {
			if (list_.empty()) {
				return false;
			}

			auto it = list_.begin();
			if (predicate(*it)) {
				value = *it;
				map_.erase(value);
				list_.erase(it);
				return true;
			}

			return false;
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

		std::size_t erase(const T& value) {
			auto it = map_.find(value);
			if (it != map_.end()) {
				list_.erase(it->second);
				map_.erase(it);
				return 1;
			}
			return 0;
		}

		std::size_t size() const {
			return list_.size();
		}

		bool empty() const {
			return list_.empty();
		}

		void clear() {
			list_.clear();
			map_.clear();
		}

	private:
		std::list<T> list_;
		std::unordered_map<T, typename std::list<T>::iterator> map_;
	};
}

#endif // OSPREY_UTIL_FIFOSET_HPP
