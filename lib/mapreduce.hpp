#include <functional>
#include <thread>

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
				threads.emplace_back([&, t]() {
					for (std::size_t i = t; i < input_data.size(); i += num_threads) {
						mapped_data[i] = map_func(input_data[i]);
					}
				});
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
	};
}
