#include "features/SongLibrary.hpp"

#include "features/SngReader.hpp"
#include "twitch/TwitchBot.hpp"
#include "core/Paths.hpp"

#include <fstream>
#include <thread>
#include <charconv>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <chrono>
#include <cwctype>

std::mutex SongLibrary::mtx;
json SongLibrary::songs = json::array();
std::string SongLibrary::cachedPayload;
std::atomic<bool> SongLibrary::isScanning{ false };
std::atomic<bool> SongLibrary::rescanRequested{ false };
std::atomic<bool> SongLibrary::shuttingDown{ false };
std::vector<ScannedSong> SongLibrary::songLibrary;

namespace
{
	std::mutex scanThreadMtx;
	std::thread scanThread;
}

void SongLibrary::Initialize()
{
	LoadCache();
	ScanAsync();
	StartWatcher();
}

void SongLibrary::LoadCache()
{
	static const fs::path cachePath = Paths::SongsCacheFile();

	std::lock_guard<std::mutex> lock(mtx);
	std::error_code cacheEc;
	if (fs::exists(cachePath, cacheEc) && !cacheEc)
	{
		try
		{
			std::ifstream in(cachePath);
			json parsed = json::parse(in);
			if (parsed.is_array())
			{
				songs = std::move(parsed);
				songLibrary.clear();
				songLibrary.reserve(songs.size());

				for (const auto& item : songs)
				{
					ScannedSong s;
					s.artist = item.value("artist", "");
					s.name = item.value("name", "");

					if (IsBlank(s.name) || IsBlank(s.artist)) { continue; }

					s.charter = item.value("charter", "");
					s.genre = item.value("genre", "");
					s.songLengthMs = item.value("length", int64_t{ 0 });
					s.instruments = item.value("instruments", uint16_t{ 0 });

					std::string folderUtf8 = item.value("path", "");
					if (!folderUtf8.empty())
					{
						s.folder = std::filesystem::path(
							reinterpret_cast<const char8_t*>(folderUtf8.data()),
							reinterpret_cast<const char8_t*>(folderUtf8.data() + folderUtf8.size()));
					}

					songLibrary.push_back(std::move(s));
				}
			}
		}
		catch (const std::exception&)
		{
			songs = json::array();
			songLibrary.clear();
		}
	}
	RebuildPayloadLocked();
}

std::filesystem::path SongLibrary::FindSongFolder(std::string_view currentSongRaw)
{
	std::string normRaw = NormalizeAlphaNum(currentSongRaw);
	if (normRaw.empty()) { return {}; }

	std::lock_guard<std::mutex> lock(mtx);
	std::filesystem::path bestMatch;
	size_t bestScore = 0;

	for (const ScannedSong& song : songLibrary)
	{
		std::string normName = NormalizeAlphaNum(song.name);
		if (normName.empty() || normRaw.find(normName) == std::string::npos) { continue; }

		size_t score = normName.size();
		std::string normArtist = NormalizeAlphaNum(song.artist);
		if (!normArtist.empty() && normRaw.find(normArtist) != std::string::npos)
		{
			score += normArtist.size() + 100;
		}

		std::string normCharter = NormalizeAlphaNum(song.charter);
		if (!normCharter.empty() && normRaw.find(normCharter) != std::string::npos)
		{
			score += normCharter.size() + 50;
		}

		if (score > bestScore)
		{
			bestScore = score;
			bestMatch = song.folder;
		}
	}

	return bestMatch;
}

std::string SongLibrary::GetPayload()
{
	std::lock_guard<std::mutex> lock(mtx);
	return cachedPayload;
}

std::string SongLibrary::StripCloneHeroTags(std::string_view input)
{
	std::string out;
	out.reserve(input.size());

	size_t i = 0;
	while (i < input.size())
	{
		if (input[i] == '<')
		{
			size_t close = input.find('>', i + 1);
			if (close != std::string_view::npos)
			{
				i = close + 1;
				continue;
			}
		}
		out.push_back(input[i++]);
	}

	static constexpr std::string_view invisibleSeqs[] = {
		"\xE2\x80\x8B", // U+200B Zero-Width Space
		"\xE2\x80\x8C", // U+200C Zero-Width Non-Joiner
		"\xE2\x80\x8D", // U+200D Zero-Width Joiner
		"\xE2\x80\x8E", // U+200E Left-to-Right Mark
		"\xE2\x80\x8F", // U+200F Right-to-Left Mark
		"\xEF\xBB\xBF", // U+FEFF Zero-Width No-Break Space / BOM
		"\xE2\xA0\x80", // U+2800 Braille Pattern Blank
		"\xE3\x85\xA4"  // U+3164 Hangul Filler
	};

	for (std::string_view seq : invisibleSeqs)
	{
		size_t pos = 0;
		while ((pos = out.find(seq, pos)) != std::string::npos)
		{
			out.erase(pos, seq.size());
		}
	}

	size_t first = out.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) { return ""; }
	size_t last = out.find_last_not_of(" \t\r\n");
	return out.substr(first, (last - first + 1));
}

std::string SongLibrary::NormalizeAlphaNum(std::string_view input)
{
	std::string out;
	out.reserve(input.size());
	for (unsigned char c : input)
	{
		if (c < 128 && std::isalnum(static_cast<unsigned char>(c)))
		{
			out.push_back(static_cast<char>(std::tolower(c)));
		}
	}
	return out;
}

bool SongLibrary::IsBlank(std::string_view sv)
{
	for (unsigned char c : sv)
	{
		if (c > 0x20) { return false; }
	}
	return true;
}

std::string SongLibrary::ToLowerAscii(std::string_view sv)
{
	std::string out;
	out.reserve(sv.size());
	for (unsigned char c : sv)
	{
		if (c >= 'A' && c <= 'Z') { out.push_back(static_cast<char>(c + 32)); }
		else { out.push_back(static_cast<char>(c)); }
	}
	return out;
}

bool SongLibrary::TryParseInt(std::string_view sv, int64_t& out)
{
	if (sv.empty()) { return false; }
	auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
	return ec == std::errc{};
}

void SongLibrary::RebuildPayloadLocked()
{
	std::vector<std::string> artists, genres, charters;
	std::unordered_map<std::string, uint32_t> artistIdx, genreIdx, charterIdx;

	auto intern = [](const std::string& val,
		std::vector<std::string>& table,
		std::unordered_map<std::string, uint32_t>& map) -> uint32_t {
		auto [it, inserted] = map.emplace(val, static_cast<uint32_t>(table.size()));
		if (inserted) { table.push_back(val); }
		return it->second;
	};

	json rows = json::array();
	for (const ScannedSong& s : songLibrary)
	{
		if (IsBlank(s.name) || IsBlank(s.artist)) { continue; }

		uint32_t a = intern(s.artist, artists, artistIdx);
		uint32_t c = intern(s.charter, charters, charterIdx);
		uint32_t g = intern(s.genre, genres, genreIdx);
		int64_t lenSec = (s.songLengthMs > 0) ? (s.songLengthMs / 1000) : 0;

		rows.push_back(json::array({ a, s.name, c, g, lenSec, s.instruments }));
	}

	json msg = {
		{ "action", "song_list" },
		{ "v", 2 },
		{ "scanning", isScanning.load() },
		{ "a", std::move(artists) },
		{ "g", std::move(genres) },
		{ "c", std::move(charters) },
		{ "d", std::move(rows) }
	};

	cachedPayload = msg.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string SongLibrary::StripParentheticals(std::string_view input)
{
	std::string out;
	out.reserve(input.size());

	int parenDepth = 0;
	int bracketDepth = 0;

	for (char c : input)
	{
		if (c == '(') { ++parenDepth; continue; }
		if (c == ')' && parenDepth > 0) { --parenDepth; continue; }
		if (c == '[') { ++bracketDepth; continue; }
		if (c == ']' && bracketDepth > 0) { --bracketDepth; continue; }

		if (parenDepth == 0 && bracketDepth == 0)
		{
			out.push_back(c);
		}
	}

	for (unsigned char c : out)
	{
		if (c >= 128 || std::isalnum(c)) { return out; }
	}
	return std::string(input);
}

std::vector<std::string> SongLibrary::TokenizeWords(std::string_view input)
{
	std::vector<std::string> tokens;
	std::string current;

	for (unsigned char c : input)
	{
		if (c >= 128 || std::isalnum(c))
		{
			current.push_back(c < 128 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
		}
		else if (!current.empty())
		{
			tokens.push_back(std::move(current));
			current.clear();
		}
	}

	if (!current.empty()) { tokens.push_back(std::move(current)); }
	return tokens;
}

int64_t SongLibrary::FindSongLengthMs(std::string_view query)
{
	std::string lowerQuery = ToLowerAscii(query);
	size_t first = lowerQuery.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) { return 0; }
	lowerQuery.erase(0, first);
	if (lowerQuery.starts_with("any ")) { return 0; }

	std::string cleanQuery = StripParentheticals(query);
	std::string normCleanQuery = NormalizeAlphaNum(cleanQuery);
	std::vector<std::string> queryTokens = TokenizeWords(cleanQuery);
	if (queryTokens.empty()) { return 0; }

	auto allTokensPresent = [&](const std::vector<std::string>& needle) -> bool {
		if (needle.empty()) { return false; }
		for (const std::string& t : needle)
		{
			if (std::find(queryTokens.begin(), queryTokens.end(), t) == queryTokens.end())
			{
				return false;
			}
		}
		return true;
	};

	std::lock_guard<std::mutex> lock(mtx);

	for (const ScannedSong& song : songLibrary)
	{
		if (song.songLengthMs <= 0) { continue; }

		std::string full = ToLowerAscii(song.artist + " - " + song.name);
		if (full == lowerQuery) { return song.songLengthMs; }

		std::string cleanFull = NormalizeAlphaNum(song.artist + " " + StripParentheticals(song.name));
		if (!normCleanQuery.empty() && cleanFull == normCleanQuery)
		{
			return song.songLengthMs;
		}
	}

	int64_t bestLength = 0;
	size_t bestScore = 0;

	for (const ScannedSong& song : songLibrary)
	{
		if (song.songLengthMs <= 0) { continue; }

		std::vector<std::string> cleanNameTokens = TokenizeWords(StripParentheticals(song.name));
		std::vector<std::string> fullNameTokens = TokenizeWords(song.name);

		bool matchedClean = allTokensPresent(cleanNameTokens);
		bool matchedFull = !matchedClean && allTokensPresent(fullNameTokens);
		if (!matchedClean && !matchedFull) { continue; }

		const auto& matchedTokens = matchedClean ? cleanNameTokens : fullNameTokens;
		size_t matchedChars = 0;
		for (const std::string& t : matchedTokens) { matchedChars += t.size(); }

		std::vector<std::string> artistTokens = TokenizeWords(song.artist);
		bool artistMatched = allTokensPresent(artistTokens);

		float coverage = static_cast<float>(matchedTokens.size()) / static_cast<float>(queryTokens.size());
		if (!artistMatched && (matchedChars < 3 || coverage < 0.60f))
		{
			continue;
		}

		size_t score = matchedChars * 10 + matchedTokens.size() * 20;
		if (artistMatched) { score += 500; }
		if (matchedTokens.size() == queryTokens.size()) { score += 100; }

		if (score > bestScore)
		{
			bestScore = score;
			bestLength = song.songLengthMs;
		}
	}

	return bestLength;
}

void SongLibrary::ScanAsync()
{
	if (shuttingDown.load()) { return; }

	bool expected = false;
	if (!isScanning.compare_exchange_strong(expected, true))
	{
		rescanRequested.store(true);
		return;
	}

	{
		std::lock_guard<std::mutex> lock(mtx);
		RebuildPayloadLocked();
	}

	std::lock_guard<std::mutex> tLock(scanThreadMtx);
	if (scanThread.joinable())
	{
		scanThread.join();
	}

	scanThread = std::thread([]() {
		const fs::path cachePath = Paths::SongsCacheFile();

		while (!shuttingDown.load())
		{
			rescanRequested.store(false);
			std::vector<std::string> folders;
			{
				std::lock_guard<std::mutex> cfgLock(Config::mtx);
				folders = Config::data.songFolders;
			}

			std::vector<ScannedSong> scanned;

			try
			{
				for (const std::string& folderPath : folders)
				{
					if (shuttingDown.load()) { break; }
					if (folderPath.empty()) { continue; }

					std::error_code ec;
					std::filesystem::path rawPath = Paths::FromUtf8(folderPath);
					std::filesystem::path absPath = std::filesystem::absolute(rawPath, ec);
					std::filesystem::path longRootPath = rawPath;

					if (!ec)
					{
						absPath.make_preferred();
						std::wstring nativePath = absPath.wstring();
						if (nativePath.starts_with(L"\\\\?\\"))
						{
							longRootPath = std::filesystem::path(nativePath);
						}
						else if (nativePath.starts_with(L"\\\\"))
						{
							longRootPath = std::filesystem::path(L"\\\\?\\UNC\\" + nativePath.substr(2));
						}
						else
						{
							longRootPath = std::filesystem::path(L"\\\\?\\" + nativePath);
						}
					}

					if (!std::filesystem::exists(longRootPath, ec))
					{
						std::cerr << "Songs directory not found: " << folderPath << std::endl;
						continue;
					}

					auto options = std::filesystem::directory_options::skip_permission_denied;

					std::filesystem::recursive_directory_iterator it(longRootPath, options, ec);
					std::filesystem::recursive_directory_iterator end;

					while (it != end && !shuttingDown.load())
					{
						if (ec)
						{
							ec.clear();
							it.increment(ec);
							continue;
						}

						bool isFile = it->is_regular_file(ec);
						if (!ec && isFile)
						{
							auto applyMetadataField = [](ScannedSong& song, std::string_view rawKey, std::string_view rawVal) {
								std::string key = StripCloneHeroTags(rawKey);
								std::transform(key.begin(), key.end(), key.begin(),
									[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

								std::string val = StripCloneHeroTags(rawVal);

								if (key == "name") { song.name = std::move(val); }
								else if (key == "artist") { song.artist = std::move(val); }
								else if (key == "charter" || (key == "frets" && song.charter.empty()))
								{
									song.charter = std::move(val);
								}
								else if (key == "genre") { song.genre = std::move(val); }
								else if (key == "song_length")
								{
									int64_t ms = 0;
									if (TryParseInt(val, ms) && ms > 0) { song.songLengthMs = ms; }
								}
								else if (key.starts_with("diff_"))
								{
									int64_t diff = -1;
									if (TryParseInt(val, diff) && diff >= 0)
									{
										if (key == "diff_guitar") { song.instruments |= InstrumentGuitar; }
										else if (key == "diff_bass") { song.instruments |= InstrumentBass; }
										else if (key == "diff_rhythm") { song.instruments |= InstrumentRhythm; }
										else if (key == "diff_drums") { song.instruments |= InstrumentDrums; }
										else if (key == "diff_drums_real") { song.instruments |= InstrumentDrums; }
										else if (key == "diff_keys") { song.instruments |= InstrumentKeys; }
									}
								}
							};

							std::wstring filename = it->path().filename().wstring();
							std::transform(filename.begin(), filename.end(), filename.begin(), ::towlower);

							if (filename == L"song.ini")
							{
								std::ifstream file(it->path());
								if (file.is_open())
								{
									ScannedSong song;
									std::string line;

									while (std::getline(file, line))
									{
										if (line.starts_with("\xEF\xBB\xBF"))
										{
											line.erase(0, 3);
										}

										size_t eq = line.find('=');
										if (eq == std::string::npos) { continue; }

										applyMetadataField(
											song,
											std::string_view(line).substr(0, eq),
											std::string_view(line).substr(eq + 1));
									}

									if (!IsBlank(song.name) && !IsBlank(song.artist))
									{
										song.folder = it->path().parent_path();
										scanned.push_back(std::move(song));
									}
								}
							}
							else if (SngReader::IsSngFile(it->path()))
							{
								ScannedSong song;
								bool ok = SngReader::ReadMetadata(it->path(), [&](std::string_view k, std::string_view v) {
									applyMetadataField(song, k, v);
								});
								if (ok && !IsBlank(song.name) && !IsBlank(song.artist))
								{
									song.folder = it->path();
									scanned.push_back(std::move(song));
								}
							}
						}
						else if (it->is_directory(ec) && !ec)
						{
							std::wstring dirName = it->path().filename().wstring();
							if (dirName == L".synchotic" || dirName == L".dm-sync")
							{
								it.disable_recursion_pending();
								ec.clear();
								it.increment(ec);
								continue;
							}
						}

						ec.clear();
						it.increment(ec);
						if (ec)
						{
							it.disable_recursion_pending();
							ec.clear();
							it.increment(ec);
						}
					}
				}

				if (shuttingDown.load()) { break; }

				std::unordered_map<std::string, size_t> seen;
				seen.reserve(scanned.size());

				std::vector<ScannedSong> deduped;
				deduped.reserve(scanned.size());

				for (ScannedSong& s : scanned)
				{
					std::string key = ToLowerAscii(s.artist) + '\x1F' + ToLowerAscii(s.name) + '\x1F' + ToLowerAscii(s.charter);

					auto [it, inserted] = seen.emplace(std::move(key), deduped.size());
					if (inserted)
					{
						deduped.push_back(std::move(s));
					}
					else
					{
						ScannedSong& existing = deduped[it->second];
						existing.instruments |= s.instruments;
						if (existing.songLengthMs <= 0 && s.songLengthMs > 0) { existing.songLengthMs = s.songLengthMs; }
						if (existing.genre.empty() && !s.genre.empty()) { existing.genre = std::move(s.genre); }
						if (existing.charter.empty() && !s.charter.empty()) { existing.charter = std::move(s.charter); }
					}
				}

				scanned = std::move(deduped);

				std::sort(scanned.begin(), scanned.end(), [](const ScannedSong& a, const ScannedSong& b) {
					std::string aArt = ToLowerAscii(a.artist);
					std::string bArt = ToLowerAscii(b.artist);
					if (aArt != bArt) { return aArt < bArt; }
					return ToLowerAscii(a.name) < ToLowerAscii(b.name);
				});

				nlohmann::json jArray = nlohmann::json::array();
				for (const ScannedSong& s : scanned)
				{
					jArray.push_back({
						{ "artist", s.artist },
						{ "name", s.name },
						{ "charter", s.charter },
						{ "genre", s.genre },
						{ "length", s.songLengthMs },
						{ "instruments", s.instruments },
						{ "path", Paths::ToUtf8(s.folder) }
					});
				}

				std::string newPayload;
				std::string serializedCache;
				bool changed = false;

				{
					std::lock_guard<std::mutex> lock(mtx);
					changed = (jArray != songs);
					if (changed)
					{
						serializedCache = jArray.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
					}
					songs = std::move(jArray);
					songLibrary = std::move(scanned);
					RebuildPayloadLocked();
					newPayload = cachedPayload;
				}

				if (changed && !shuttingDown.load())
				{
					fs::path tmpPath = cachePath;
					tmpPath += ".tmp";
					std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
					if (out.is_open())
					{
						out << serializedCache;
						out.flush();
						const bool writeOk = out.good();
						out.close();
						if (writeOk)
						{
							Paths::AtomicReplaceFile(tmpPath, cachePath);
						}
						else
						{
							std::error_code ec;
							fs::remove(tmpPath, ec);
						}
					}
				}

				if (!shuttingDown.load())
				{
					TwitchBot::SendToRelay(newPayload);
				}
			}
			catch (const std::exception& e)
			{
				std::ofstream log(Paths::ErrorLogFile(), std::ios::app);
				log << "[Crash] " << e.what() << "\n";
			}

			if (!rescanRequested.exchange(false))
			{
				break;
			}
		}

		isScanning.store(false);
	});
}

bool SongLibrary::IsScanning()
{
	return isScanning;
}

namespace
{
	struct WatchedFolder
	{
		HANDLE dirHandle = INVALID_HANDLE_VALUE;
		OVERLAPPED overlapped{};
		std::vector<DWORD> buffer = std::vector<DWORD>(4096);
		bool pendingIo = false;
	};

	std::thread watcherThread;
	HANDLE watcherStopEvent = nullptr;

	bool EndsWithInsensitive(std::wstring_view str, std::wstring_view suffix)
	{
		if (str.size() < suffix.size()) { return false; }
		size_t offset = str.size() - suffix.size();
		for (size_t i = 0; i < suffix.size(); ++i)
		{
			if (std::towlower(str[offset + i]) != std::towlower(suffix[i])) { return false; }
		}
		return true;
	}

	bool IsRelevantChange(const BYTE* data, DWORD bytesTransferred)
	{
		if (bytesTransferred == 0) { return true; }

		DWORD offset = 0;
		while (offset < bytesTransferred)
		{
			const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(data + offset);
			std::wstring_view name(info->FileName, info->FileNameLength / sizeof(wchar_t));

			if (EndsWithInsensitive(name, L"song.ini") ||
				EndsWithInsensitive(name, L".sng") ||
				info->Action == FILE_ACTION_ADDED ||
				info->Action == FILE_ACTION_REMOVED ||
				info->Action == FILE_ACTION_RENAMED_OLD_NAME ||
				info->Action == FILE_ACTION_RENAMED_NEW_NAME)
			{
				return true;
			}

			if (info->NextEntryOffset == 0) { break; }
			offset += info->NextEntryOffset;
		}

		return false;
	}

	bool IssueRead(WatchedFolder& wf)
	{
		ResetEvent(wf.overlapped.hEvent);
		constexpr DWORD filter =
			FILE_NOTIFY_CHANGE_FILE_NAME |
			FILE_NOTIFY_CHANGE_DIR_NAME |
			FILE_NOTIFY_CHANGE_LAST_WRITE;

		BOOL ok = ReadDirectoryChangesW(
			wf.dirHandle,
			wf.buffer.data(),
			static_cast<DWORD>(wf.buffer.size() * sizeof(DWORD)),
			TRUE,
			filter,
			nullptr,
			&wf.overlapped,
			nullptr
		);

		wf.pendingIo = (ok != FALSE);
		return wf.pendingIo;
	}

	void WatcherLoop(std::vector<std::string> folders)
	{
		std::vector<std::unique_ptr<WatchedFolder>> watched;
		std::vector<HANDLE> waitHandles;
		waitHandles.push_back(watcherStopEvent);

		for (const std::string& folder : folders)
		{
			if (folder.empty()) { continue; }
			std::error_code ec;
			std::filesystem::path p = Paths::FromUtf8(folder);
			if (!std::filesystem::exists(p, ec) || !std::filesystem::is_directory(p, ec)) { continue; }
			if (waitHandles.size() >= MAXIMUM_WAIT_OBJECTS) { break; }

			HANDLE hDir = CreateFileW(
				p.c_str(),
				FILE_LIST_DIRECTORY,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
				nullptr
			);

			if (hDir == INVALID_HANDLE_VALUE) { continue; }

			auto wf = std::make_unique<WatchedFolder>();
			wf->dirHandle = hDir;
			wf->overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

			if (wf->overlapped.hEvent && IssueRead(*wf))
			{
				waitHandles.push_back(wf->overlapped.hEvent);
				watched.push_back(std::move(wf));
			}
			else
			{
				if (wf->overlapped.hEvent) { CloseHandle(wf->overlapped.hEvent); }
				CloseHandle(hDir);
			}
		}

		if (watched.empty()) { return; }

		constexpr auto debounceDuration = std::chrono::milliseconds(2000);
		bool pendingRescan = false;
		auto rescanDeadline = std::chrono::steady_clock::now();

		while (true)
		{
			DWORD timeoutMs = INFINITE;
			if (pendingRescan)
			{
				auto now = std::chrono::steady_clock::now();
				if (now >= rescanDeadline)
				{
					timeoutMs = 0;
				}
				else
				{
					timeoutMs = static_cast<DWORD>(
						std::chrono::duration_cast<std::chrono::milliseconds>(rescanDeadline - now).count());
				}
			}

			DWORD waitRes = WaitForMultipleObjects(
				static_cast<DWORD>(waitHandles.size()),
				waitHandles.data(),
				FALSE,
				timeoutMs
			);

			if (waitRes == WAIT_OBJECT_0) { break; }

			if (waitRes == WAIT_TIMEOUT)
			{
				if (pendingRescan)
				{
					if (SongLibrary::IsScanning())
					{
						rescanDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
					}
					else
					{
						pendingRescan = false;
						std::cout << "[SongLibrary] Folder change detected — rescanning...\n";
						SongLibrary::ScanAsync();
					}
				}
				continue;
			}

			if (waitRes == WAIT_FAILED)
			{
				std::cerr << "[SongLibrary] WaitForMultipleObjects failed (" << GetLastError() << "), stopping watcher.\n";
				break;
			}

			if (waitRes > WAIT_OBJECT_0 && waitRes < WAIT_OBJECT_0 + waitHandles.size())
			{
				size_t idx = static_cast<size_t>(waitRes - WAIT_OBJECT_0 - 1);
				WatchedFolder& wf = *watched[idx];

				DWORD bytesTransferred = 0;
				if (GetOverlappedResult(wf.dirHandle, &wf.overlapped, &bytesTransferred, FALSE))
				{
					if (IsRelevantChange(reinterpret_cast<const BYTE*>(wf.buffer.data()), bytesTransferred))
					{
						pendingRescan = true;
						rescanDeadline = std::chrono::steady_clock::now() + debounceDuration;
					}
				}
				else
				{
					DWORD err = GetLastError();
					if (err == ERROR_NOTIFY_ENUM_DIR || err == ERROR_MORE_DATA)
					{
						pendingRescan = true;
						rescanDeadline = std::chrono::steady_clock::now() + debounceDuration;
					}
				}

				IssueRead(wf);
			}
		}

		for (auto& wf : watched)
		{
			if (wf->pendingIo)
			{
				CancelIoEx(wf->dirHandle, &wf->overlapped);
				WaitForSingleObject(wf->overlapped.hEvent, 100);
			}
			CloseHandle(wf->overlapped.hEvent);
			CloseHandle(wf->dirHandle);
		}
	}
}

void SongLibrary::StartWatcher()
{
	StopWatcher();

	std::vector<std::string> folders;
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		folders = Config::data.songFolders;
	}
	if (folders.empty()) { return; }

	watcherStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!watcherStopEvent) { return; }

	watcherThread = std::thread(WatcherLoop, std::move(folders));
}

void SongLibrary::StopWatcher()
{
	if (watcherStopEvent)
	{
		SetEvent(watcherStopEvent);
	}
	if (watcherThread.joinable())
	{
		watcherThread.join();
	}
	if (watcherStopEvent)
	{
		CloseHandle(watcherStopEvent);
		watcherStopEvent = nullptr;
	}
}

void SongLibrary::Shutdown()
{
	shuttingDown.store(true);
	StopWatcher();
	std::lock_guard<std::mutex> tLock(scanThreadMtx);
	if (scanThread.joinable())
	{
		scanThread.join();
	}
}