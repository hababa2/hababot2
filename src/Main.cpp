#include "TwitchBot.hpp"
#include "Window.hpp"
#include "Events.hpp"
#include "SongQueue.hpp"
#include "SongLibrary.hpp"
#include "BackgroundPattern.hpp"
#include "Config.hpp"
#include "OAuth.hpp"
#include "Paths.hpp"
#include "Updater.hpp"

#include <boost/asio.hpp>

#include <thread>
#include <chrono>

namespace asio = boost::asio;

int main()
{
	Updater::CleanupOldBinary();
	Paths::Initialize();
	Config::Load();

	OAuth::TryRestoreSession();

	if (!Window::Initialize()) { return 1; }

	asio::io_context ioc;
	auto workGuard = asio::make_work_guard(ioc);
	asio::ssl::context ctx(asio::ssl::context::tls_client);
	ctx.set_verify_mode(asio::ssl::verify_none);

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

		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}

	workGuard.reset();
	ioc.stop();
	if (networkThread.joinable()) { networkThread.join(); }

	BackgroundPattern::Shutdown();
	OAuth::Shutdown();
	Window::Shutdown();
	SongLibrary::StopWatcher();

	return 0;
}