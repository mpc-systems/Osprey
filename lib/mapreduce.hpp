#ifndef OSPREY_LIB_MAPREDUCE_HPP
#define OSPREY_LIB_MAPREDUCE_HPP

#include <functional>
#include <thread>
#include <unordered_map>

namespace osprey::lib {
	// General MapReduce Framework
	class MapReduce {
	public:
		template <typename InputType, typename OutputType>
		static void
		map(const std::vector<InputType>& input_data, std::vector<OutputType>& mapped_data,
			std::function<OutputType(const InputType&)> map_func, std::size_t num_threads) {
			std::vector<std::thread> threads;

			for (std::size_t t = 0; t < num_threads; ++t) {
				std::atomic<std::uint32_t> tid = 0;
				threads.emplace_back([&, t]() {
					std::uint32_t oid = thread_counter.load();
					tid = gettid();
					// while (oid == 2) {
					// 	std::this_thread::sleep_for(std::chrono::milliseconds(1000));
					// }
					for (std::size_t i = t; i < input_data.size(); i += num_threads) {
						mapped_data[i] = map_func(input_data[i]);
					}
				});
				while (tid.load() == 0) {
					std::this_thread::yield();
				}
				MapReduce::osprey_ids[tid.load()] = thread_counter++;
			}

			for (auto& thread : threads) {
				thread.join();
			}
		}

		template <typename OutputType>
		static void reduce(
			const std::vector<OutputType>& mapped_data, OutputType& result,
			std::function<OutputType(const OutputType&, const OutputType&)> reduce_func
		) {
			for (std::size_t i = 0; i < mapped_data.size(); i++) {
				result = reduce_func(result, mapped_data[i]);
			}
		}

	protected:
		static std::uint32_t getoid(std::uint32_t tid) {
			return MapReduce::osprey_ids[tid];
		}

	private:
		inline static std::atomic<std::uint32_t> thread_counter = 1;
		static std::unordered_map<std::uint32_t, std::uint32_t> osprey_ids;
	};
}
#endif
