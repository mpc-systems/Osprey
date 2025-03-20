#include "lib/mapreduce.hpp"

namespace osprey::lib {
	std::unordered_map<std::uint32_t, std::uint32_t> MapReduce::osprey_ids = {
		{static_cast<std::uint32_t>(gettid()), 0}};
}
