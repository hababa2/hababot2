#pragma once

#include <boost/asio/ssl/context.hpp>

namespace TlsContext
{
	void ConfigureClient(boost::asio::ssl::context& ctx);
}

