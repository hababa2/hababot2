#include "PatchNotes.hpp"

#include "Config.hpp"
#include "Theme.hpp"
#include "TwitchBot.hpp"
#include "Window.hpp"

#include "imgui.h"
#include "json.hpp"

#include <winhttp.h>

#include <algorithm>
#include <sstream>
#include <thread>

using json = nlohmann::json;

bool PatchNotes::isOpen = false;
bool PatchNotes::showAll = false;
std::string PatchNotes::targetVersion;

std::atomic<PatchNotes::FetchState> PatchNotes::fetchState{ FetchState::Idle };
std::mutex PatchNotes::dataMtx;
std::vector<ReleaseNote> PatchNotes::releases;
std::string PatchNotes::fetchError;

std::string PatchNotes::NormalizeVersion(std::string_view v)
{
	while (!v.empty() && (v.front() == 'v' || v.front() == 'V' || v.front() == ' '))
	{
		v.remove_prefix(1);
	}
	return std::string(v);
}

void PatchNotes::CheckOnStartup(const std::string& currentVersion)
{
	const std::string normCurrent = NormalizeVersion(currentVersion);
	const std::string normSeen = NormalizeVersion(Config::data.lastSeenVersion);

	if (normCurrent.empty()) { return; }

	if (normSeen.empty())
	{
		Config::data.lastSeenVersion = normCurrent;
		Config::Save();
		return;
	}

	if (normSeen != normCurrent)
	{
		Config::data.lastSeenVersion = normCurrent;
		Config::Save();
		OpenLatest(normCurrent);
	}
}

void PatchNotes::OpenLatest(const std::string& currentVersion)
{
	targetVersion = NormalizeVersion(currentVersion);
	showAll = false;
	isOpen = true;
	FetchReleasesAsync(false);
}

void PatchNotes::OpenAll()
{
	showAll = true;
	isOpen = true;
	FetchReleasesAsync(false);
}

void PatchNotes::FetchReleasesAsync(bool forceRefresh)
{
	FetchState cur = fetchState.load();
	if (cur == FetchState::Loading) { return; }
	if (cur == FetchState::Loaded && !forceRefresh) { return; }

	fetchState.store(FetchState::Loading);

	std::thread([]() {
		HINTERNET hSession = WinHttpOpen(L"Hababot2/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
			WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
		if (!hSession)
		{
			std::lock_guard<std::mutex> lock(dataMtx);
			fetchError = "Failed to initialize HTTP session.";
			fetchState.store(FetchState::Error);
			return;
		}

		HINTERNET hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
		HINTERNET hRequest = hConnect
			? WinHttpOpenRequest(hConnect, L"GET", L"/repos/hababa2/Hababot2/releases?per_page=20",
				nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
			: nullptr;

		DWORD statusCode = 0;
		std::string responseBody;

		if (hRequest)
		{
			const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
			if (WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(wcslen(headers)),
				WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(hRequest, nullptr))
			{
				DWORD sz = sizeof(statusCode);
				WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
					WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &sz, WINHTTP_NO_HEADER_INDEX);

				DWORD avail = 0;
				while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
				{
					std::string chunk(avail, '\0');
					DWORD read = 0;
					if (WinHttpReadData(hRequest, chunk.data(), avail, &read) && read > 0)
					{
						chunk.resize(read);
						responseBody += chunk;
					}
				}
			}
		}

		if (hRequest) WinHttpCloseHandle(hRequest);
		if (hConnect) WinHttpCloseHandle(hConnect);
		WinHttpCloseHandle(hSession);

		if (statusCode != 200)
		{
			std::lock_guard<std::mutex> lock(dataMtx);
			fetchError = (statusCode == 403)
				? "GitHub API rate limit reached. Try again later or view releases on GitHub."
				: ("Could not fetch patch notes (HTTP " + std::to_string(statusCode) + ").");
			fetchState.store(FetchState::Error);
			return;
		}

		json parsed = json::parse(responseBody, nullptr, false);
		if (parsed.is_discarded() || !parsed.is_array())
		{
			std::lock_guard<std::mutex> lock(dataMtx);
			fetchError = "Unexpected response from GitHub.";
			fetchState.store(FetchState::Error);
			return;
		}

		std::vector<ReleaseNote> loaded;
		for (const auto& item : parsed)
		{
			if (!item.is_object() || item.value("draft", false)) { continue; }

			ReleaseNote note;
			note.tag = item.value("tag_name", "");
			note.title = item.value("name", note.tag);
			if (note.title.empty()) { note.title = note.tag; }

			std::string published = item.value("published_at", "");
			note.date = (published.size() >= 10) ? published.substr(0, 10) : published;
			note.body = item.value("body", "");
			note.htmlUrl = item.value("html_url", "https://github.com/hababa2/Hababot2/releases");

			loaded.push_back(std::move(note));
		}

		{
			std::lock_guard<std::mutex> lock(dataMtx);
			releases = std::move(loaded);
			fetchError.clear();
		}
		fetchState.store(FetchState::Loaded);
	}).detach();
}

void PatchNotes::RenderMarkdownBody(const std::string& body)
{
	if (body.empty())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
		ImGui::TextUnformatted("No release notes provided.");
		ImGui::PopStyleColor();
		return;
	}

	auto stripInlineMd = [](std::string s) {
		size_t pos = 0;
		while ((pos = s.find("**", pos)) != std::string::npos) { s.erase(pos, 2); }
		pos = 0;
		while ((pos = s.find('`', pos)) != std::string::npos) { s.erase(pos, 1); }
		return s;
	};

	std::istringstream stream(body);
	std::string line;
	while (std::getline(stream, line))
	{
		if (!line.empty() && line.back() == '\r') { line.pop_back(); }

		size_t first = line.find_first_not_of(" \t");
		if (first == std::string::npos)
		{
			ImGui::Spacing();
			continue;
		}
		std::string trimmed = line.substr(first);

		if (trimmed == "---" || trimmed == "***")
		{
			ImGui::Separator();
		}
		else if (trimmed.starts_with("### ") || trimmed.starts_with("## ") || trimmed.starts_with("# "))
		{
			size_t textStart = trimmed.find(' ') + 1;
			std::string heading = stripInlineMd(trimmed.substr(textStart));
			ImGui::Spacing();
			ImGui::PushFont(TwitchBot::boldFont);
			ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().accent);
			ImGui::TextWrapped("%s", heading.c_str());
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}
		else if (trimmed.starts_with("- ") || trimmed.starts_with("* "))
		{
			std::string item = stripInlineMd(trimmed.substr(2));
			ImGui::Bullet();
			ImGui::SameLine();
			ImGui::TextWrapped("%s", item.c_str());
		}
		else
		{
			std::string text = stripInlineMd(trimmed);
			ImGui::TextWrapped("%s", text.c_str());
		}
	}
}

void PatchNotes::Render()
{
	if (!isOpen) { return; }

	ImGuiViewport* mainVp = ImGui::GetMainViewport();

	ImGuiWindowClass winClass;
	winClass.ParentViewportId = mainVp->ID;
	winClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoTaskBarIcon;
	if (Config::data.window.alwaysOnTop) { winClass.ViewportFlagsOverrideSet |= ImGuiViewportFlags_TopMost; }
	else { winClass.ViewportFlagsOverrideClear |= ImGuiViewportFlags_TopMost; }

	ImGui::SetNextWindowClass(&winClass);
	ImGui::SetNextWindowSize(ImVec2(560.0f, 460.0f), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowPos(mainVp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
		ImGuiWindowFlags_NoMove;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	bool began = ImGui::Begin("##PatchNotesWindow", &isOpen, flags);
	ImGui::PopStyleVar();

	if (!began)
	{
		ImGui::End();
		return;
	}

	Window::EnableNativeTitleBarDrag(ImGui::GetWindowViewport()->PlatformHandle, 40, false);

	const ThemeData& theme = Theme::Current();
	const float dpi = ImGui::GetWindowDpiScale();
	const float titleBarH = 32.0f * dpi;
	const ImVec2 winPos = ImGui::GetWindowPos();
	const ImVec2 winSize = ImGui::GetWindowSize();
	ImDrawList* dl = ImGui::GetWindowDrawList();

	dl->AddRectFilled(winPos, ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
		ImGui::ColorConvertFloat4ToU32(theme.popupBg));
	dl->AddRectFilled(winPos, ImVec2(winPos.x + winSize.x, winPos.y + titleBarH),
		ImGui::ColorConvertFloat4ToU32(theme.titleBar));

	const char* headerTitle = showAll ? "Patch Notes" : "What's New in Hababot2";
	ImGui::PushFont(TwitchBot::boldFont);
	ImGui::SetCursorPos(ImVec2(12.0f * dpi, (titleBarH - ImGui::GetTextLineHeight()) * 0.5f));
	ImGui::PushStyleColor(ImGuiCol_Text, theme.titleBarText);
	ImGui::TextUnformatted(headerTitle);
	ImGui::PopStyleColor();
	ImGui::PopFont();

	const float closeW = 36.0f * dpi;
	ImGui::SetCursorPos(ImVec2(winSize.x - closeW, 0.0f));
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme.closeHovered);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme.closeActive);
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
	if (ImGui::Button("X##ClosePatchNotes", ImVec2(closeW, titleBarH)))
	{
		isOpen = false;
	}
	ImGui::PopStyleVar();
	ImGui::PopStyleColor(3);

	// Content area
	const float pad = 14.0f * dpi;
	const float footerH = 44.0f * dpi;
	ImGui::SetCursorPos(ImVec2(pad, titleBarH + pad));

	ImGui::BeginChild("PatchNotesScroll",
		ImVec2(winSize.x - pad * 2.0f, winSize.y - titleBarH - footerH - pad * 1.5f), false);

	const FetchState state = fetchState.load();
	if (state == FetchState::Loading || state == FetchState::Idle)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, theme.textMuted);
		ImGui::TextUnformatted("Fetching release notes from GitHub...");
		ImGui::PopStyleColor();
	}
	else if (state == FetchState::Error)
	{
		std::string errCopy;
		{
			std::lock_guard<std::mutex> lock(dataMtx);
			errCopy = fetchError;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
		ImGui::TextWrapped("%s", errCopy.c_str());
		ImGui::PopStyleColor();
		ImGui::Spacing();
		if (ImGui::Button("Retry")) { FetchReleasesAsync(true); }
	}
	else
	{
		std::vector<ReleaseNote> snapshot;
		{
			std::lock_guard<std::mutex> lock(dataMtx);
			snapshot = releases;
		}

		if (snapshot.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, theme.textMuted);
			ImGui::TextUnformatted("No releases found on GitHub.");
			ImGui::PopStyleColor();
		}
		else if (!showAll)
		{
			const ReleaseNote* active = &snapshot.front();
			for (const auto& r : snapshot)
			{
				if (NormalizeVersion(r.tag) == targetVersion)
				{
					active = &r;
					break;
				}
			}

			ImGui::PushFont(TwitchBot::boldFont);
			ImGui::TextUnformatted(active->title.c_str());
			ImGui::PopFont();

			ImGui::PushStyleColor(ImGuiCol_Text, theme.textMuted);
			ImGui::Text("%s  |  %s", active->tag.c_str(), active->date.c_str());
			ImGui::PopStyleColor();

			ImGui::Separator();
			ImGui::Spacing();
			RenderMarkdownBody(active->body);
		}
		else
		{
			for (size_t i = 0; i < snapshot.size(); ++i)
			{
				const auto& r = snapshot[i];
				std::string label = r.title + " (" + r.date + ")##rel_" + std::to_string(i);
				ImGuiTreeNodeFlags nodeFlags = (i == 0) ? ImGuiTreeNodeFlags_DefaultOpen : 0;

				if (ImGui::CollapsingHeader(label.c_str(), nodeFlags))
				{
					ImGui::Indent(6.0f * dpi);
					RenderMarkdownBody(r.body);
					ImGui::Unindent(6.0f * dpi);
					ImGui::Spacing();
				}
			}
		}
	}

	ImGui::EndChild();

	ImGui::SetCursorPos(ImVec2(pad, winSize.y - footerH + 6.0f * dpi));
	ImGui::Separator();
	ImGui::SetCursorPos(ImVec2(pad, winSize.y - footerH + 12.0f * dpi));

	if (!showAll)
	{
		if (ImGui::Button("View All Patch Notes"))
		{
			showAll = true;
		}
		ImGui::SameLine();
	}

	if (ImGui::Button("Open on GitHub"))
	{
		Window::OpenUrl("https://github.com/hababa2/Hababot2/releases");
	}

	const float okBtnW = 80.0f * dpi;
	ImGui::SameLine(winSize.x - pad - okBtnW);
	ImGui::PushStyleColor(ImGuiCol_Button, theme.accent);
	ImGui::PushStyleColor(ImGuiCol_Text, Theme::AccentText());
	if (ImGui::Button("Got it", ImVec2(okBtnW, 0.0f)))
	{
		isOpen = false;
	}
	ImGui::PopStyleColor(2);

	dl->AddRect(winPos, ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
		ImGui::ColorConvertFloat4ToU32(theme.border));

	ImGui::End();
}