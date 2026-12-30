#include "twitch/TwitchBot.hpp"
#include "ui/Window.hpp"
#include "twitch/Events.hpp"
#include "features/SongQueue.hpp"
#include "features/SongLibrary.hpp"
#include "media/BackgroundPattern.hpp"
#include "media/Badges.hpp"
#include "media/Emotes.hpp"
#include "core/Config.hpp"
#include "net/OAuth.hpp"
#include "net/TlsContext.hpp"
#include "core/Paths.hpp"
#include "core/TaskPool.hpp"
#include "net/Updater.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <chrono>
#include <exception>
#include <fstream>
#include <iostream>
#include <thread>

namespace asio = boost::asio;

int main()
{
	try
	{
		Paths::Initialize();
		Updater::CleanupOldBinary();
		Config::Load();

		OAuth::TryRestoreSession();

		if (!Window::Initialize())
		{
			std::cerr << "[STARTUP] Window::Initialize() failed.\n";
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[STARTUP] Window::Initialize() failed.\n";
			return 1;
		}

		asio::io_context ioc;
		auto workGuard = asio::make_work_guard(ioc);

		asio::ssl::context ctx(asio::ssl::context::tlsv12_client);
		TlsContext::ConfigureClient(ctx);

		TwitchBot::Initialize(ioc, ctx);

		std::thread networkThread([&ioc]() { ioc.run(); });

		Window::SetRenderCallback([]() {
			TwitchBot::Render();
			Window::Render();
		});

		while (Window::Update())
		{
			TwitchBot::Render();
			if (!Window::Resizing())
			{
				Window::Render();
			}

			if (Window::Minimized())
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(16));
			}
		}

		TwitchBot::Shutdown();
		workGuard.reset();
		ioc.stop();
		if (networkThread.joinable()) { networkThread.join(); }

		OAuth::Shutdown();
		SongLibrary::Shutdown();
		TaskPool::Shutdown();

		BackgroundPattern::Shutdown();
		Emotes::Shutdown();
		Badges::Shutdown();
		SongQueue::Shutdown();
		Window::Shutdown();

		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << "[FATAL] Unhandled exception: " << e.what() << "\n";
		std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
		errLog << "[FATAL] Unhandled exception: " << e.what() << "\n";
		return 1;
	}
	catch (...)
	{
		std::cerr << "[FATAL] Unhandled unknown exception.\n";
		std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
		errLog << "[FATAL] Unhandled unknown exception.\n";
		return 1;
	}
}
