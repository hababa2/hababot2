#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

class TaskPool
{
public:
	static void Post(std::function<void()> task);
	static bool IsShuttingDown();
	static void Shutdown();

private:
	static void EnsureStartedLocked();
	static void WorkerLoop();

	static std::mutex mtx;
	static std::condition_variable cv;
	static std::queue<std::function<void()>> tasks;
	static std::vector<std::thread> workers;
	static bool started;
	static std::atomic<bool> shuttingDown;
};
