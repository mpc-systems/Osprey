#ifndef OSPREY_UTIL_INTERVALSET_HPP
#define OSPREY_UTIL_INTERVALSET_HPP

#include <map>
#include <cstdint>
#include <utility>

#include "lib/page.hpp"
#include "util/address.hpp"

namespace osprey::util {
class IntervalSet {
public:
	using addr_t = PageAddress;
	using len_t  = std::uint64_t;  // number of pages

private:
	using map_type = std::map<addr_t, len_t>;

	map_type read_intervals_;
	map_type write_intervals_;

public:
	IntervalSet() = default;

	bool empty() const noexcept {
		return read_intervals_.empty() && write_intervals_.empty();
	}

	std::size_t size() const noexcept {
		std::size_t count = 0;
		for (const auto &kv : read_intervals_) {
			count += kv.second;
		}
		for (const auto &kv : write_intervals_) {
			count += kv.second;
		}
		return count;
	}

	// Insert a single page at address v.
	//
	// Returns true if the logical state changed:
	//   - new read page
	//   - new write page
	//   - read upgraded to write
	//
	// Returns false if:
	//   - inserting read into an existing read or write page
	//   - inserting write into an existing write page
	bool insert(addr_t v) {
		const bool want_write = v.is_write_page_address();

		if (want_write) {
			// If already write, nothing to do.
			if (contains_in(write_intervals_, v)) {
				return false;
			}

			// If currently read, remove from read intervals first.
			auto it_read = find_in(read_intervals_, v);
			if (it_read != read_intervals_.end()) {
				remove_page_from_interval(read_intervals_, it_read, v);
			}

			// Insert into write intervals (merge with adjacent write intervals).
			insert_into_map(write_intervals_, v);
			return true;
		} else {
			// want read
			// If already write, read is suppressed by write: no change.
			if (contains_in(write_intervals_, v)) {
				return false;
			}

			// If already read, no change.
			if (contains_in(read_intervals_, v)) {
				return false;
			}

			// Insert into read intervals (merge with adjacent read intervals).
			insert_into_map(read_intervals_, v);
			return true;
		}
	}

	std::size_t erase(addr_t v) {
		// Try write intervals first.
		auto it_w = find_in(write_intervals_, v);
		if (it_w != write_intervals_.end()) {
			remove_page_from_interval(write_intervals_, it_w, v);
			return 1;
		}

		// Then try read intervals.
		auto it_r = find_in(read_intervals_, v);
		if (it_r != read_intervals_.end()) {
			remove_page_from_interval(read_intervals_, it_r, v);
			return 1;
		}

		return 0;
	}

	// Contains check (either read or write).
	bool contains(addr_t v) const {
		return contains_in(write_intervals_, v) || contains_in(read_intervals_, v);
	}

	bool contains_read(addr_t v) const {
		return contains_in(read_intervals_, v);
	}

	bool contains_write(addr_t v) const {
		return contains_in(write_intervals_, v);
	}

	template <class F>
	void foreach_read(F &&f) const {
		for (const auto &kv : read_intervals_) {
			f(kv.first, kv.second); // (start_address, length_in_pages)
		}
	}

	template <class F>
	void foreach_write(F &&f) const {
		for (const auto &kv : write_intervals_) {
			f(kv.first, kv.second); // (start_address, length_in_pages)
		}
	}

private:
	// Check if v is contained in any interval of m.
	bool contains_in(const map_type &m, addr_t v) const {
		if (m.empty()) {
			return false;
		}

		auto it_hi = m.upper_bound(v);
		if (it_hi == m.begin()) {
			return false;
		}

		auto it_lo = std::prev(it_hi);
		return contains_addr(it_lo, v);
	}

	// Find interval that contains v in m, or m.end().
	typename map_type::iterator find_in(map_type &m, addr_t v) {
		if (m.empty()) {
			return m.end();
		}

		auto it_hi = m.upper_bound(v);
		if (it_hi == m.begin()) {
			return m.end();
		}

		auto it_lo = std::prev(it_hi);
		if (contains_addr(it_lo, v)) {
			return it_lo;
		}
		return m.end();
	}

	// Check if v is inside the interval pointed to by it in map m.
	bool contains_addr(typename map_type::const_iterator it, addr_t v) const {
		if (it == map_type::const_iterator{}) {
			return false;
		}

		addr_t start = it->first;
		len_t  len   = it->second;

		// Half-open [start, end)
		addr_t end = start + len * lib::page_size;

		bool ge_start = !(v < start);
		bool lt_end   = (v < end);
		return ge_start && lt_end;
	}

	// Insert page v into given map m (read or write), assuming:
	//   - v is not already contained in any interval in m.
	// Merges with left/right neighbors if contiguous.
	void insert_into_map(map_type &m, addr_t v) {
		if (m.empty()) {
			m.emplace(v, 1);
			return;
		}

		auto it_hi = m.upper_bound(v);
		auto it_lo = (it_hi == m.begin()) ? m.end() : std::prev(it_hi);

		bool merge_left  = false;
		bool merge_right = false;

		// Check adjacency on left
		if (it_lo != m.end()) {
			addr_t lo_start = it_lo->first;
			len_t  lo_len   = it_lo->second;

			addr_t lo_last = lo_start + (lo_len - 1) * lib::page_size;
			addr_t lo_next = lo_last + lib::page_size;

			if (lo_next == v) {
				merge_left = true;
			}
		}

		// Check adjacency on right
		if (it_hi != m.end()) {
			addr_t hi_start = it_hi->first;
			addr_t v_next   = v + lib::page_size;

			if (v_next == hi_start) {
				merge_right = true;
			}
		}

		// Merge both sides: [lo_start ...], v, [hi_start ...]
		if (merge_left && merge_right) {
			len_t &lo_len = it_lo->second;
			len_t  hi_len = it_hi->second;

			lo_len = lo_len + 1 + hi_len;
			m.erase(it_hi);
			return;
		}

		// Merge left only
		if (merge_left) {
			len_t &lo_len = it_lo->second;
			lo_len += 1;
			return;
		}

		// Merge right only
		if (merge_right) {
			len_t  hi_len = it_hi->second;
			len_t  new_len = hi_len + 1;
			m.erase(it_hi);
			m.emplace(v, new_len);
			return;
		}

		// Standalone new interval
		m.emplace(v, 1);
	}

	// Remove a single page v from interval pointed by it in map m.
	// Assumes:
	//   - it != m.end()
	//   - contains_addr(it, v) is true
	// Splits interval into up to two intervals:
	//   [start, v) and (v, end).
	void remove_page_from_interval(map_type &m, typename map_type::iterator it, addr_t v) {
		addr_t start = it->first;
		len_t  len   = it->second;

		// Find page index via stepping by lib::page_size until we hit v.
		len_t left_len = 0;
		addr_t cur = start;
		while (!(cur == v) && left_len < len) {
			cur = cur + lib::page_size;
			++left_len;
		}

		if (left_len >= len) {
			// v not actually inside; defensively do nothing.
			return;
		}

		len_t right_len = len - left_len - 1;

		m.erase(it);

		if (left_len > 0) {
			m.emplace(start, left_len);
		}

		if (right_len > 0) {
			addr_t right_start = v + lib::page_size;
			m.emplace(right_start, right_len);
		}
	}
};
} // namespace osprey::util

#endif // OSPREY_UTIL_INTERVALSET_HPP
