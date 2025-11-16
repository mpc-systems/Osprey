#ifndef OSPREY_UTIL_PRIORITYLOCK_HPP
#define OSPREY_UTIL_PRIORITYLOCK_HPP

#include <mutex>
#include <condition_variable>
#include <list>
#include <thread>
#include <stdexcept>

namespace osprey::util {
	class PriorityLock {
		public:
		// Low-priority shared lock
		void lock_low() {
			std::unique_lock<std::mutex> lk(m_);

			++waiting_low_;
			// Low can only start when there is no active high
			cv_low_.wait(lk, [&] {
				return active_high_ == 0;
			});
			--waiting_low_;
			++active_low_;   // shared among lows
		}

		void unlock_low() {
			std::unique_lock<std::mutex> lk(m_);
			if (active_low_ == 0) {
				throw std::runtime_error("unlock_low() without low owner");
			}

			--active_low_;

			// When last low leaves, if no high is active,
			// allow waiting lows to proceed.
			if (active_low_ == 0 && active_high_ == 0 && waiting_low_ > 0) {
				cv_low_.notify_all();
			}
		}

		// High-priority shared lock
		void lock_high() {
			std::unique_lock<std::mutex> lk(m_);

			// *** Key change: high does NOT wait on active_low_ ***
			// It just marks itself as active.
			++active_high_;

			// From now on, any new low lock attempts will block in lock_low(),
			// because lock_low() waits on (active_high_ == 0).
		}

		void unlock_high() {
			std::unique_lock<std::mutex> lk(m_);
			if (active_high_ == 0) {
				throw std::runtime_error("unlock_high() without high owner");
			}

			--active_high_;

			// When last high leaves, allow waiting lows to proceed.
			if (active_high_ == 0 && waiting_low_ > 0) {
				cv_low_.notify_all();
			}
		}

	private:
		std::mutex m_;
		std::condition_variable cv_low_;

		int active_low_  = 0; // # low owners
		int active_high_ = 0; // # high owners
		int waiting_low_ = 0; // # low waiters
	};

}
#endif // OSPREY_UTIL_PRIORITYLOCK_HPP
