#pragma once

#include <mutex>
#include <optional>
#include <queue>

template <typename T>
class ThreadSafeQueue
{
public:
	void Push(T item)
	{
		std::lock_guard<std::mutex> lock(mtx);
		queue.push(std::move(item));
	}

	std::optional<T> TryPop()
	{
		std::lock_guard<std::mutex> lock(mtx);
		if (queue.empty()) { return std::nullopt; }
		T item = std::move(queue.front());
		queue.pop();
		return item;
	}

	bool Empty() const
	{
		std::lock_guard<std::mutex> lock(mtx);
		return queue.empty();
	}

private:
	mutable std::mutex mtx;
	std::queue<T> queue;
};
