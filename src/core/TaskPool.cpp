#include "core/TaskPool.hpp"

#include <iostream>

std::mutex TaskPool::mtx;
std::condition_variable TaskPool::cv;
std::queue<std::function<void()>> TaskPool::tasks;
std::vector<std::thread> TaskPool::workers;
bool TaskPool::started = false;
std::atomic<bool> TaskPool::shuttingDown{ false };

void TaskPool::EnsureStartedLocked()
{
	if (started || shuttingDown.load()) { return; }
	started = true;

	constexpr size_t WorkerCount = 4;
	workers.reserve(WorkerCount);
	for (size_t i = 0; i < WorkerCount; ++i)
	{
		workers.emplace_back(WorkerLoop);
	}
}

void TaskPool::Post(std::function<void()> task)
{
	if (!task || shuttingDown.load()) { return; }

	{
		std::lock_guard<std::mutex> lock(mtx);
		if (shuttingDown.load()) { return; }
		EnsureStartedLocked();
		tasks.push(std::move(task));
	}
	cv.notify_one();
}

bool TaskPool::IsShuttingDown()
{
	return shuttingDown.load();
}

void TaskPool::Shutdown()
{
	std::vector<std::thread> toJoin;
	{
		std::lock_guard<std::mutex> lock(mtx);
		shuttingDown.store(true);
		std::queue<std::function<void()>> empty;
		tasks.swap(empty);
		toJoin.swap(workers);
	}
	cv.notify_all();

	for (std::thread& t : toJoin)
	{
		if (t.joinable()) { t.join(); }
	}
}

void TaskPool::WorkerLoop()
{
	while (true)
	{
		std::function<void()> task;
		{
			std::unique_lock<std::mutex> lock(mtx);
			cv.wait(lock, []() { return shuttingDown.load() || !tasks.empty(); });
			if (shuttingDown.load() && tasks.empty()) { return; }
			task = std::move(tasks.front());
			tasks.pop();
		}

		try
		{
			task();
		}
		catch (const std::exception& e)
		{
			std::cerr << "[TaskPool] Unhandled task exception: " << e.what() << "\n";
		}
		catch (...)
		{
			std::cerr << "[TaskPool] Unhandled unknown task exception.\n";
		}
	}
}
