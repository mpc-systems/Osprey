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

		void push(std::size_t oid, const T& value) {
			auto it = map_.find(value);
			if (it != map_.end()) {
				// Move to back
				list_[it->second.first].erase(it->second.second);
			}
			map_[value] = {oid, list_[oid].insert(list_[oid].end(), value)};
		}

		T pop(std::size_t oid) {
			if (list_[oid].empty()) {
				throw std::out_of_range("FIFOSet is empty");
			}
			T value = list_[oid].front();
			map_.erase(value);
			list_[oid].pop_front();
			return value;
		}

		bool pop_if(std::size_t oid, T& value, const std::function<bool(const T&)>& predicate) {
			if (list_[oid].empty()) {
				return false;
			}

			auto it = list_[oid].begin();
			if (predicate(*it)) {
				value = *it;
				map_.erase(value);
				list_[oid].erase(it);
				return true;
			}

			return false;
		}

		bool pop_longest_if(T& value, const std::function<bool(const T&, std::size_t)>& predicate) {
			if (list_[max_length_index_].empty()) {
				return false;
			}

			auto it = list_[max_length_index_].begin();
			if (predicate(*it, list_lengths_[max_length_index_])) {
				value = *it;
				map_.erase(value);
				list_[max_length_index_].erase(it);
				return true;
			}

			return false;
		}

		bool try_update(std::size_t oid, const T& value) {
			auto it  = map_.find(value);
			if (it != map_.end()) {
				// Move to back
				list_[it->second.first].erase(it->second.second);
				map_[value] = {oid, list_[oid].insert(list_[oid].end(), value)};
				return true;
			}
			return false;
		}

		template <typename Iterator>
		void insert(std::size_t oid, Iterator first, Iterator last) {
			for (auto it = first; it != last; ++it) {
				push(oid, *it);
			}
		}

		bool contains(const T& value) const {
			return map_.find(value) != map_.end();
		}

		std::size_t erase(const T& value) {
			auto it = map_.find(value);
			if (it != map_.end()) {
				list_[it->second.first].erase(it->second.second);
				map_.erase(it);
				return 1;
			}
			return 0;
		}

		std::size_t size() const {
			return map_.size();
		}

		std::string size_str() const {
			std::string size = "";
			for (std::size_t i = 0; i < lib::max_supported_threads; i++) {
				size += std::to_string(list_lengths_[i]);
				if (i != lib::max_supported_threads - 1) {
					size += ", ";
				}
			}
			return "{" + size + "}";
		}

		bool empty() const {
			return map_.empty();
		}

		void clear() {
			for (auto& lst : list_) {
				lst.clear();
			}
			map_.clear();
		}

		void add_length(std::size_t oid, std::size_t length) {
			list_lengths_[oid] += length;
			if (list_lengths_[oid] > list_lengths_[max_length_index_]) {
				max_length_index_ = oid;
			}
		}

		void sub_length(std::size_t oid, std::size_t length) {
			if (length > list_lengths_[oid]) {
				list_lengths_[oid] = 0;
			} else {
				list_lengths_[oid] -= length;
			}
			if (oid == max_length_index_) {
				// Recompute max_length_index_
				max_length_index_ = 0;
				for (std::size_t i = 1; i < lib::max_supported_threads; i++) {
					if (list_lengths_[i] > list_lengths_[max_length_index_]) {
						max_length_index_ = i;
					}
				}
			}
		}

		void sub_longest_length(std::size_t length) {
			if (length > list_lengths_[max_length_index_]) {
				list_lengths_[max_length_index_] = 0;
			} else {
				list_lengths_[max_length_index_] -= length;
			}
			// Recompute max_length_index_
			max_length_index_ = 0;
			for (std::size_t i = 1; i < lib::max_supported_threads; i++) {
				if (list_lengths_[i] > list_lengths_[max_length_index_]) {
					max_length_index_ = i;
				}
			}
		}

	private:
		std::array<std::list<T>, lib::max_supported_threads> list_;
		std::unordered_map<T, std::pair<std::size_t, typename std::list<T>::iterator>> map_;

		std::array<std::size_t, lib::max_supported_threads> list_lengths_ = {0};
		std::size_t max_length_index_ = 0;
	};
}

#endif // OSPREY_UTIL_FIFOSET_HPP
