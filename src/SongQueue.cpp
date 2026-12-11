#include "SongQueue.hpp"

#include "TwitchBot.hpp"
#include "SongLibrary.hpp"
#include "Window.hpp"
#include "Config.hpp"
#include "Theme.hpp"
#include "Paths.hpp"

#include "imgui.h"

#include "stb_image.h"

#include "json.hpp"

#include <fstream>
#include <iostream>
#include <cstdlib>
#include <filesystem>

#include <wincrypt.h>
#include <d3d11.h>

std::mutex SongQueue::mtx;

std::deque<SongRequest> SongQueue::songQueue;
std::string SongQueue::currentSongDisplay;
std::string SongQueue::currentSongRequester;
int64_t SongQueue::currentSongLengthMs = 0;
std::filesystem::file_time_type SongQueue::lastSongWriteTime{};
std::chrono::steady_clock::time_point SongQueue::lastSongPollTime{};

ID3D11ShaderResourceView* SongQueue::currentAlbumArt;
ID3D11ShaderResourceView* SongQueue::defaultAlbumArt;
std::string SongQueue::currentAlbumArtDataUri;
std::string SongQueue::defaultAlbumArtDataUri;

HANDLE SongQueue::JobHandle = nullptr;
HANDLE SongQueue::ProcessHandle = nullptr;

void SongQueue::LoadFromConfig()
{
	std::lock_guard<std::mutex> lock(mtx);

	songQueue.clear();
	for (const auto& item : Config::data.queue.items)
	{
		int64_t len = item.lengthMs > 0
			? item.lengthMs
			: SongLibrary::FindSongLengthMs(item.request);
		songQueue.push_back(SongRequest{ item.request, item.requester, len });
	}
}

void SongQueue::SaveToConfig()
{
	{
		std::lock_guard<std::mutex> lock(mtx);
		Config::data.queue.items.clear();

		for (const auto& song : songQueue)
		{
			Config::data.queue.items.push_back({ song.request, song.requester, song.lengthMs });
		}
	}

	Config::Save();
}

std::string SongQueue::FormatDuration(int64_t ms)
{
	if (ms <= 0) { return ""; }

	int64_t totalSec = ms / 1000;
	int64_t hours = totalSec / 3600;
	int64_t mins = (totalSec % 3600) / 60;
	int64_t secs = totalSec % 60;

	char buf[32];
	if (hours > 0)
	{
		snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", hours, mins, secs);
	}
	else
	{
		snprintf(buf, sizeof(buf), "%lld:%02lld", mins, secs);
	}
	return std::string(buf);
}

void SongQueue::RenderSongQueue()
{
	const ThemeData& t = Theme::Current();
	ImGuiViewport* viewport = ImGui::GetMainViewport();
	const float dpiScale = viewport->DpiScale;

	ImGui::BeginChild("SongQueue", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

	ImGui::PushFont(TwitchBot::boldFont);
	ImGui::PushStyleColor(ImGuiCol_Text, t.accent);
	ImGui::TextUnformatted("Now Playing");
	ImGui::PopStyleColor();
	ImGui::PopFont();

	constexpr ImVec2 artSize(64.0f, 64.0f);
	ID3D11ShaderResourceView* activeArt = currentAlbumArt ? currentAlbumArt : defaultAlbumArt;

	if (activeArt)
	{
		ImGui::Image((void*)activeArt, artSize);
	}
	else
	{
		ImVec2 p = ImGui::GetCursorScreenPos();
		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->AddRectFilled(p, ImVec2(p.x + artSize.x, p.y + artSize.y), ImGui::ColorConvertFloat4ToU32(t.surface), 6.0f);
		dl->AddRect(p, ImVec2(p.x + artSize.x, p.y + artSize.y), ImGui::ColorConvertFloat4ToU32(t.border), 6.0f);
		ImGui::Dummy(artSize);
	}

	ImGui::SameLine(0.0f, 10.0f);

	ImGui::BeginGroup();
	if (!currentSongDisplay.empty())
	{
		ImGui::PushFont(TwitchBot::font);
		ImGui::TextWrapped("%s", currentSongDisplay.c_str());
		ImGui::PopFont();

		std::string lenStr = FormatDuration(currentSongLengthMs);

		if (!currentSongRequester.empty() || !lenStr.empty())
		{
			ImGui::PushFont(TwitchBot::headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
			
			if (!currentSongRequester.empty() && !lenStr.empty())
			{
				ImGui::TextWrapped("Requested by %s  •  %s", currentSongRequester.c_str(), lenStr.c_str());
			}
			else if (!currentSongRequester.empty())
			{
				ImGui::TextWrapped("Requested by %s", currentSongRequester.c_str());
			}
			else
			{
				ImGui::TextUnformatted(lenStr.c_str());
			}

			ImGui::PopStyleColor();
			ImGui::PopFont();
		}
	}
	else
	{
		ImGui::PushFont(TwitchBot::headerFont);
		ImGui::TextDisabled("In Menus / Idle");
		ImGui::PopFont();
	}
	ImGui::EndGroup();

	ImGui::Spacing();

	float footerHeight = 36.0f * dpiScale;
	ImGui::BeginChild("QueueListScroll", ImVec2(0, -footerHeight), false);
	if (Config::data.queue.queueVisible)
	{
		int64_t totalMs = 0;
		int unknownCount = 0;
		for (const auto& song : songQueue)
		{
			if (song.lengthMs > 0) { totalMs += song.lengthMs; }
			else { unknownCount++; }
		}

		ImGui::PushFont(TwitchBot::boldFont);
		ImGui::Text("Song Queue (%zu)", songQueue.size());
		ImGui::PopFont();

		std::string totalText = (totalMs > 0)
			? ("Total: " + FormatDuration(totalMs) + (unknownCount > 0 ? "+" : ""))
			: "";

		float rightOffset = 0.0f;
		constexpr float popBtnSize = 24.0f;
		if (!Config::data.window.detachQueueWindow)
		{
			rightOffset += popBtnSize;
		}
		if (!totalText.empty())
		{
			rightOffset += ImGui::CalcTextSize(totalText.c_str()).x + (rightOffset > 0.0f ? 8.0f : 0.0f);
		}

		if (rightOffset > 0.0f)
		{
			ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - rightOffset * dpiScale);

			if (!totalText.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
				ImGui::TextUnformatted(totalText.c_str());
				ImGui::PopStyleColor();
			}

			if (!Config::data.window.detachQueueWindow)
			{
				if (!totalText.empty()) { ImGui::SameLine(0.0f, 8.0f); }

				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.14f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 1.0f, 1.0f, 0.22f));
				ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

				if (ImGui::Button("\xE2\x86\x97##PopOutQueue", ImVec2(popBtnSize * dpiScale, popBtnSize * dpiScale)))
				{
					Config::data.window.detachQueueWindow = true;
					Config::Save();
				}
				if (ImGui::IsItemHovered())
				{
					ImGui::PushFont(TwitchBot::headerFont);
					ImGui::SetTooltip("Pop out Song Queue");
					ImGui::PopFont();
				}

				ImGui::PopStyleVar();
				ImGui::PopStyleColor(3);
			}
		}

		ImGui::Separator();

		ImGui::PushFont(TwitchBot::headerFont);
		if (songQueue.empty())
		{
			ImGui::TextDisabled("Queue is empty.\nType !sr <Artist - Song> in chat!");
		}
		else
		{
			for (size_t i = 0; i < songQueue.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				if (ImGui::SmallButton("X"))
				{
					songQueue.erase(songQueue.begin() + i);
					ImGui::PopID();

					BroadcastQueue();
					SaveToConfig();

					break;
				}

				ImGui::SameLine();

				SongRequest& song = songQueue[i];
				std::string lenStr = FormatDuration(song.lengthMs);

				ImGui::PushFont(TwitchBot::font);
				if (!lenStr.empty())
				{
					ImGui::TextWrapped("%zu. %s  [%s]", i + 1, song.request.c_str(), lenStr.c_str());
				}
				else
				{
					ImGui::TextWrapped("%zu. %s", i + 1, song.request.c_str());
				}
				ImGui::PopFont();

				ImGui::PushFont(TwitchBot::headerFont);
				ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
				ImGui::Text("   Requested by %s", song.requester.c_str());
				ImGui::PopStyleColor();
				ImGui::PopFont();

				ImGui::PopID();
			}
		}
		ImGui::PopFont();
	}

	ImGui::EndChild();

	ImGui::PushFont(TwitchBot::font);
	ImGui::PushStyleColor(ImGuiCol_Button, t.closeActive);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.closeHovered);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.closeActive);
	if (ImGui::Button("Clear Queue", ImVec2(-1, 30 * dpiScale)))
	{
		songQueue.clear();

		BroadcastQueue();
		SaveToConfig();
	}

	ImGui::PopStyleColor(3);
	ImGui::PopFont();

	ImGui::EndChild();
}

void SongQueue::UpdateCurrentSong()
{
	auto now = std::chrono::steady_clock::now();

	if (now - lastSongPollTime < std::chrono::milliseconds(1000)) { return; }
	lastSongPollTime = now;

	std::error_code ec;

	if (!std::filesystem::exists(Config::data.currentSongPath, ec)) { return; }

	auto writeTime = std::filesystem::last_write_time(Config::data.currentSongPath, ec);
	if (ec || writeTime == lastSongWriteTime) { return; }
	lastSongWriteTime = writeTime;

	std::ifstream file(Config::data.currentSongPath);
	if (!file.is_open()) { return; }

	std::string rawContents;
	std::string formattedDisplay;
	std::string line;

	while (std::getline(file, line))
	{
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
		{
			line.pop_back();
		}
		if (line.empty()) { continue; }

		rawContents += line + " ";

		if (!formattedDisplay.empty()) { formattedDisplay += " - "; }
		formattedDisplay += line;
	}

	if (formattedDisplay.empty())
	{
		currentSongDisplay.clear();
		currentSongRequester.clear();
		currentSongLengthMs = 0;
		ClearAlbumArt();
		BroadcastNowPlaying();
		return;
	}

	if (formattedDisplay != currentSongDisplay)
	{
		currentSongDisplay = formattedDisplay;
		currentSongRequester.clear();
		currentSongLengthMs = SongLibrary::FindSongLengthMs(rawContents);
		UpdateAlbumArt(rawContents);

		for (auto it = songQueue.begin(); it != songQueue.end(); ++it)
		{
			if (DoesSongMatchRequest(rawContents, it->request))
			{
				currentSongRequester = it->requester;
				if (it->lengthMs > 0) { currentSongLengthMs = it->lengthMs; }
				songQueue.erase(it);

				BroadcastQueue();
				SaveToConfig();
				break;
			}
		}

		BroadcastNowPlaying();
	}
}

bool SongQueue::DoesSongMatchRequest(std::string_view currentSongRaw, std::string_view requestQuery)
{
	std::string strippedSong = SongLibrary::StripParentheticals(currentSongRaw);
	std::string strippedQuery = SongLibrary::StripParentheticals(requestQuery);

	std::vector<std::string> songTokens = SongLibrary::TokenizeWords(currentSongRaw);
	std::vector<std::string> strippedSongTokens = SongLibrary::TokenizeWords(strippedSong);
	std::vector<std::string> rawQueryTokens = SongLibrary::TokenizeWords(strippedQuery);

	if (songTokens.empty() || rawQueryTokens.empty()) { return false; }

	static constexpr std::array<std::string_view, 51> fillerWords = {
		"play", "some", "something", "anything", "any", "by", "from",
		"the", "a", "an", "of", "on", "in", "to", "for", "with", "and",
		"song", "songs", "track", "tune", "chart", "drums", "drum",
		"clone", "hero", "ch", "pls", "plz", "please", "can", "you",
		"do", "we", "get", "hear", "have", "now", "want",
		"kappa", "lul", "pog", "pogchamp", "catjam", "peped", "kekw",
		"monkas", "sadge", "pepega", "ez", "clap"
	};

	auto isFiller = [&](std::string_view word) {
		return std::find(fillerWords.begin(), fillerWords.end(), word) != fillerWords.end();
	};

	std::vector<std::string> queryTokens;
	for (const std::string& token : rawQueryTokens)
	{
		if (!isFiller(token)) { queryTokens.push_back(token); }
	}

	if (queryTokens.empty()) { queryTokens = std::move(rawQueryTokens); }

	std::string fullAcronym;
	for (const std::string& token : songTokens)
	{
		if (!token.empty()) { fullAcronym.push_back(token[0]); }
	}

	std::string strictAcronym;
	for (const std::string& token : strippedSongTokens)
	{
		if (!token.empty() && !isFiller(token)) { strictAcronym.push_back(token[0]); }
	}

	auto levenshtein = [](std::string_view s1, std::string_view s2) {
		size_t len1 = s1.size();
		size_t len2 = s2.size();

		if (len1 == 0) { return len2; }
		if (len2 == 0) { return len1; }

		std::vector<size_t> col(len2 + 1);
		std::vector<size_t> prevCol(len2 + 1);

		for (size_t i = 0; i <= len2; ++i) { prevCol[i] = i; }
		for (size_t i = 0; i < len1; ++i)
		{
			col[0] = i + 1;
			for (size_t j = 0; j < len2; ++j)
			{
				col[j + 1] = std::min({
					prevCol[j + 1] + 1,
					col[j] + 1,
					prevCol[j] + (s1[i] != s2[j])
					});
			}

			col.swap(prevCol);
		}

		return prevCol[len2];
	};

	int matchedCount = 0;
	for (const std::string& qToken : queryTokens)
	{
		bool tokenMatched = false;

		for (const std::string& sToken : songTokens)
		{
			if (qToken == sToken ||
				(qToken.length() >= 5 && sToken.find(qToken) != std::string::npos) ||
				(sToken.length() >= 5 && qToken.find(sToken) != std::string::npos))
			{
				tokenMatched = true;
				break;
			}

			if (qToken.length() >= 4 && sToken.length() >= 4)
			{
				size_t dist = levenshtein(qToken, sToken);
				if (dist <= 1 || (qToken.length() >= 7 && dist <= 2))
				{
					tokenMatched = true;
					break;
				}
			}
		}

		if (!tokenMatched && qToken.length() >= 3)
		{
			if (fullAcronym.find(qToken) != std::string::npos ||
				strictAcronym.find(qToken) != std::string::npos)
			{
				tokenMatched = true;
			}
		}

		if (tokenMatched) { ++matchedCount; }
	}

	size_t requiredMatches = queryTokens.size();
	if (queryTokens.size() > 3) { requiredMatches = queryTokens.size() - 1; }
	if (queryTokens.size() > 6) { requiredMatches = queryTokens.size() - 2; }

	return matchedCount >= requiredMatches;
}

ID3D11ShaderResourceView* SongQueue::CreateSrvFromFile(ID3D11Device* device, ID3D11DeviceContext* context, const std::filesystem::path& filepath)
{
	if (!device || !context) { return nullptr; }

	FILE* f = nullptr;
	if (_wfopen_s(&f, filepath.c_str(), L"rb") != 0 || !f) { return nullptr; }

	int width = 0, height = 0, channels = 0;
	unsigned char* pixels = stbi_load_from_file(f, &width, &height, &channels, 4);
	fclose(f);

	if (!pixels) { return nullptr; }

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = static_cast<UINT>(width);
	desc.Height = static_cast<UINT>(height);
	desc.MipLevels = 0;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

	ID3D11Texture2D* tex = nullptr;
	ID3D11ShaderResourceView* srv = nullptr;

	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &tex)) && tex)
	{
		context->UpdateSubresource(tex, 0, nullptr, pixels, static_cast<UINT>(width * 4), 0);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);

		if (SUCCEEDED(device->CreateShaderResourceView(tex, &srvDesc, &srv)) && srv)
		{
			context->GenerateMips(srv);
		}
		tex->Release();
	}

	stbi_image_free(pixels);
	return srv;
}

ID3D11ShaderResourceView* SongQueue::CreateSrvFromMemory(ID3D11Device* device, ID3D11DeviceContext* context, const void* data, int size)
{
	if (!device || !context) { return nullptr; }

	int width = 0, height = 0, channels = 0;
	unsigned char* pixels = stbi_load_from_memory((unsigned char*)data, size, &width, &height, &channels, 4);

	if (!pixels) { return nullptr; }

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = static_cast<UINT>(width);
	desc.Height = static_cast<UINT>(height);
	desc.MipLevels = 0;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

	ID3D11Texture2D* tex = nullptr;
	ID3D11ShaderResourceView* srv = nullptr;

	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &tex)) && tex)
	{
		context->UpdateSubresource(tex, 0, nullptr, pixels, static_cast<UINT>(width * 4), 0);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);

		if (SUCCEEDED(device->CreateShaderResourceView(tex, &srvDesc, &srv)) && srv)
		{
			context->GenerateMips(srv);
		}
		tex->Release();
	}

	stbi_image_free(pixels);
	return srv;
}

void SongQueue::LoadDefaultAlbumArt()
{
	if (defaultAlbumArt)
	{
		defaultAlbumArt->Release();
		defaultAlbumArt = nullptr;
	}

	defaultAlbumArtDataUri.clear();
	std::error_code ec;
	std::filesystem::path customArt = Paths::DataDir() / L"custom_default_album.img";
	if (std::filesystem::exists(customArt, ec))
	{
		defaultAlbumArt = CreateSrvFromFile(Window::GetDevice(), Window::GetContext(), customArt);
		if (defaultAlbumArt)
		{
			defaultAlbumArtDataUri = EncodeFileToDataUri(customArt);
			BroadcastTheme();
			return;
		}
	}
	else
	{
		EmbeddedResource embedded = Paths::LoadEmbeddedResource(IDR_DEFAULT_ALBUM);
		if (embedded.data && embedded.size > 0)
		{
			defaultAlbumArt = CreateSrvFromMemory(Window::GetDevice(), Window::GetContext(), embedded.data, (int)embedded.size);
			defaultAlbumArtDataUri = EncodeImageToDataUri(embedded.data, embedded.size);
		}
	}
	
	BroadcastTheme();
}

void SongQueue::ClearAlbumArt()
{
	currentAlbumArtDataUri.clear();
	if (currentAlbumArt)
	{
		currentAlbumArt->Release();
		currentAlbumArt = nullptr;
	}
}

void SongQueue::UpdateAlbumArt(std::string_view currentSongRaw)
{
	ClearAlbumArt();

	std::filesystem::path folder = SongLibrary::FindSongFolder(currentSongRaw);
	if (folder.empty()) { return; }

	static constexpr std::array<const char*, 3> candidates = {
		"album.png", "album.jpg", "album.jpeg"
	};

	std::error_code ec;
	for (const char* filename : candidates)
	{
		std::filesystem::path artPath = folder / filename;
		if (std::filesystem::exists(artPath, ec))
		{
			currentAlbumArt = CreateSrvFromFile(Window::GetDevice(), Window::GetContext(), artPath);
			if (currentAlbumArt)
			{
				currentAlbumArtDataUri = EncodeFileToDataUri(artPath);
				BroadcastNowPlaying();
			}
		}
	}
}

void SongQueue::BroadcastState()
{
	nlohmann::json statePayload = {
		{ "action", "queue_state" },
		{ "requests_enabled", Config::data.queue.requestsEnabled },
		{ "queue_visible", Config::data.queue.queueVisible }
	};
	TwitchBot::SendToRelay(statePayload.dump());
	SaveToConfig();
}

void SongQueue::BroadcastQueue()
{
	nlohmann::json items = nlohmann::json::array();
	{
		std::lock_guard<std::mutex> lock(mtx);
		for (const auto& song : songQueue)
		{
			items.push_back({
				{ "query", song.request },
				{ "requester", song.requester },
				{ "length", song.lengthMs }
				});
		}
	}

	nlohmann::json payload = {
		{ "action", "queue_update" },
		{ "data", std::move(items) }
	};
	TwitchBot::SendToRelay(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

void SongQueue::BroadcastTheme()
{
	const ThemeData& t = Theme::Current();
	nlohmann::json payload = {
		{ "action", "theme_update" },
		{ "windowBg", ImVec4ToCssRgba(t.windowBg, Config::data.window.backgroundOpacity) },
		{ "titleBar", ImVec4ToCssRgba(t.titleBar) },
		{ "titleBarText", ImVec4ToCssRgba(t.titleBarText) },
		{ "text", ImVec4ToCssRgba(t.text) },
		{ "textMuted", ImVec4ToCssRgba(t.textMuted) },
		{ "accent", ImVec4ToCssRgba(t.accent) },
		{ "surface", ImVec4ToCssRgba(t.surface) },
		{ "border", ImVec4ToCssRgba(t.border) },
		{ "defaultAlbumArt", defaultAlbumArtDataUri }
	};
	TwitchBot::SendToRelay(payload.dump());
}

void SongQueue::BroadcastNowPlaying()
{
	nlohmann::json payload;
	{
		std::lock_guard<std::mutex> lock(mtx);
		payload = {
			{ "action", "now_playing" },
			{ "song", currentSongDisplay },
			{ "requester", currentSongRequester },
			{ "length", currentSongLengthMs },
			{ "album_art", currentAlbumArtDataUri }
		};
	}

	TwitchBot::SendToRelay(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

void SongQueue::AddToQueue(SongRequest&& request)
{
	int activeRequests = 0;
	for (const SongRequest& existing : songQueue)
	{
		if (existing.requester == request.requester) { ++activeRequests; }
	}

	int limit = Config::data.queue.maxRequestsPerUser;
	if (limit > 0 && activeRequests >= limit)
	{
		std::string unit = (limit == 1) ? "song" : "songs";
		TwitchBot::SendMessage("You already have " + std::to_string(limit) + " " + unit +
			" in the queue! Wait for one to play, " + request.requester);
		return;
	}

	for (const SongRequest& existing : songQueue)
	{
		std::string lowerExisting = existing.request;
		std::string lowerNew = request.request;
		std::transform(lowerExisting.begin(), lowerExisting.end(), lowerExisting.begin(), ::tolower);
		std::transform(lowerNew.begin(), lowerNew.end(), lowerNew.begin(), ::tolower);

		if (lowerExisting == lowerNew)
		{
			TwitchBot::SendMessage("\"" + existing.request + "\" is already in the queue, " + request.requester);
			return;
		}
	}
	
	if (request.lengthMs <= 0)
	{
		request.lengthMs = SongLibrary::FindSongLengthMs(request.request);
	}

	int maxLengthSec = 0;
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		maxLengthSec = Config::data.queue.maxSongLengthSec;
	}

	if (maxLengthSec > 0 && request.lengthMs / 1000 > static_cast<int64_t>(maxLengthSec))
	{
		std::string limitStr = SongQueue::FormatDuration(static_cast<int64_t>(maxLengthSec) * 1000);
		std::string songStr = SongQueue::FormatDuration(request.lengthMs);
		TwitchBot::SendMessage("That song is too long (" + songStr + "). Max allowed length is " + limitStr + ".");
		return;
	}

	{
		std::lock_guard<std::mutex> lock(mtx);
		songQueue.push_back(request);
	}

	TwitchBot::SendMessage("Added \"" + request.request + "\" to the queue (#" + std::to_string(QueueSize()) + "), " + request.requester);

	BroadcastQueue();
	SaveToConfig();
}

size_t SongQueue::QueueSize()
{
	return songQueue.size();
}

bool SongQueue::RequestsEnabled()
{
	return Config::data.queue.requestsEnabled;
}

const char* SongQueue::DetectImageMime(const uint8_t* data, size_t size)
{
	if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') { return "image/png"; }
	if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) { return "image/jpeg"; }
	if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) { return "image/webp"; }
	return "image/png";
}

std::string SongQueue::EncodeImageToDataUri(const void* data, size_t size)
{
	if (!data || size == 0 || size > 750 * 1024) { return ""; }

	DWORD b64Len = 0;
	const DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
	if (!CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, nullptr, &b64Len) || b64Len == 0) { return ""; }

	std::string b64(b64Len, '\0');
	if (!CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, b64.data(), &b64Len)) { return ""; }
	b64.resize(b64Len);

	const char* mime = DetectImageMime(static_cast<const uint8_t*>(data), size);
	return std::string("data:") + mime + ";base64," + b64;
}

std::string SongQueue::EncodeFileToDataUri(const std::filesystem::path& filepath)
{
	std::ifstream f(filepath, std::ios::binary | std::ios::ate);
	if (!f.is_open()) { return ""; }

	std::streamsize sz = f.tellg();
	if (sz <= 0 || sz > 750 * 1024) { return ""; }

	std::vector<uint8_t> buf(static_cast<size_t>(sz));
	f.seekg(0, std::ios::beg);
	if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) { return ""; }

	return EncodeImageToDataUri(buf.data(), buf.size());
}

std::string SongQueue::ImVec4ToCssRgba(const ImVec4& c, float alphaOverride)
{
	int r = static_cast<int>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
	int g = static_cast<int>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
	int b = static_cast<int>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
	float a = (alphaOverride >= 0.0f) ? std::clamp(alphaOverride, 0.0f, 1.0f) : std::clamp(c.w, 0.0f, 1.0f);

	char buf[64];
	snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3f)", r, g, b, a);
	return std::string(buf);
}