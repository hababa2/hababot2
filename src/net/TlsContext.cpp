#include "net/TlsContext.hpp"

#include "core/Paths.hpp"

#include <boost/asio/buffer.hpp>
#include <iostream>

namespace TlsContext
{
	void ConfigureClient(boost::asio::ssl::context& ctx)
	{
		boost::system::error_code ec;
		bool loadedBundle = false;
		EmbeddedResource cert = Paths::LoadEmbeddedResource(IDR_CACERT_PEM);
		if (cert.data && cert.size > 0)
		{
			ctx.add_certificate_authority(boost::asio::buffer(cert.data, cert.size), ec);
			if (ec)
			{
				std::cerr << "[TLS] add_certificate_authority failed: " << ec.message() << "\n";
			}
			else
			{
				loadedBundle = true;
			}
		}

		if (!loadedBundle)
		{
			ec.clear();
			ctx.set_default_verify_paths(ec);
			if (ec)
			{
				std::cerr << "[TLS] set_default_verify_paths failed: " << ec.message() << "\n";
			}
		}

		ec.clear();
		ctx.set_verify_mode(boost::asio::ssl::verify_peer, ec);
	}
}

