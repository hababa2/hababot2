#include "twitch/TwitchBot.hpp"

#include "core/Formatting.hpp"
#include "media/Emotes.hpp"
#include "net/OAuth.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	std::string UnescapeIrcTag(std::string_view raw)
	{
		std::string out;
		out.reserve(raw.size());
		for (size_t i = 0; i < raw.size(); ++i)
		{
			if (raw[i] == '\\' && i + 1 < raw.size())
			{
				char next = raw[++i];
				switch (next)
				{
				case 's':  out.push_back(' '); break;
				case ':':  out.push_back(';'); break;
				case '\\': out.push_back('\\'); break;
				case 'r':  out.push_back('\r'); break;
				case 'n':  out.push_back('\n'); break;
				default:   out.push_back(next); break;
				}
			}
			else
			{
				out.push_back(raw[i]);
			}
		}
		return out;
	}
}
std::optional<ChatMessage> TwitchBot::ParseMsg(std::string_view raw)
{
	ChatMessage msg{};

	if (raw.starts_with('@'))
	{
		size_t tagsEnd = raw.find(" :");
		if (tagsEnd == std::string_view::npos) { return std::nullopt; }

		std::string_view tagsStr = raw.substr(1, tagsEnd - 1);

		raw.remove_prefix(tagsEnd + 1);

		size_t pos = 0;
		while (pos < tagsStr.length())
		{
			size_t semi = tagsStr.find(';', pos);
			std::string_view kv = tagsStr.substr(pos, semi - pos);

			size_t eq = kv.find('=');
			if (eq != std::string_view::npos)
			{
				std::string_view key = kv.substr(0, eq);
				std::string_view val = kv.substr(eq + 1);

				//TODO: Hash strings and use switch-case
				if (key == "id") { msg.id = val; }
				else if (key == "user-id") { msg.userId = val; }
				else if (key == "display-name") { msg.displayName = val; }
				else if (key == "color") { msg.colorHex = val; }

				else if (key == "tmi-sent-ts") { std::from_chars(val.data(), val.data() + val.size(), msg.timestamp); }
				else if (key == "bits") { std::from_chars(val.data(), val.data() + val.size(), msg.bits); }

				else if (key == "mod") { msg.mod = (val == "1"); }
				else if (key == "vip") { msg.vip = (val == "1"); }
				else if (key == "turbo") { msg.turbo = (val == "1"); }
				else if (key == "first-msg") { msg.firstMsg = (val == "1"); }
				else if (key == "returning-chatter") { msg.returning = (val == "1"); }
				else if (key == "subscriber") { msg.subscriber = (val == "1"); }
				else if (key == "badges")
				{
					msg.rawBadgesTag = val;

					if (val.find("broadcaster") != std::string_view::npos)
					{
						msg.broadcaster = true;
					}
				}

				else if (key == "badge-info") { msg.badgeInfo = val; }
				else if (key == "custom-reward-id") { msg.customRewardId = val; }
				else if (key == "emotes") { msg.emotes = ParseEmotes(std::string{ val }); }
				else if (key == "gifs") { msg.gifs = ParseGifs(val); }

				else if (key == "reply-parent-msg-id") { msg.replyParentId = val; }
				else if (key == "reply-parent-display-name") { msg.replyParentUser = val; }
				else if (key == "reply-parent-msg-body") { msg.replyParentMsg = val; }

				else if (key == "room-id") { msg.roomId = val; }
				else if (key == "source-room-id") { msg.sourceRoomId = val; }

				else if (key == "msg-id")
				{
					if (val == "highlighted-message")
					{
						msg.headerText = "Highlighted Message";
						msg.cardType = ChatCardType::Highlighted;
					}
					else if (val == "gigantified-emote-message")
					{
						msg.isGigantified = true;
					}
				}
				else if (key == "animation-id") { msg.messageEffect = val; }
			}
			if (semi == std::string_view::npos) { break; }
			pos = semi + 1;
		}
	}

	if (raw.starts_with(':'))
	{
		size_t bang = raw.find('!');
		if (bang != std::string_view::npos)
		{
			msg.username = raw.substr(1, bang - 1);
		}

		size_t textStart = raw.find(" PRIVMSG ");
		if (textStart != std::string_view::npos)
		{
			textStart = raw.find(" :", textStart);
			if (textStart != std::string_view::npos)
			{
				msg.text = raw.substr(textStart + 2);

				while (!msg.text.empty() && (msg.text.back() == '\r' || msg.text.back() == '\n'))
				{
					msg.text.pop_back();
				}

				constexpr std::string_view actionPrefix = "\x01""ACTION ";
				if (msg.text.starts_with(actionPrefix) && msg.text.ends_with('\x01'))
				{
					msg.isAction = true;
					msg.text.erase(0, actionPrefix.length());
					msg.text.pop_back();
				}
			}
		}
	}

	if (!msg.emotes.empty() || !msg.gifs.empty())
	{
		msg.segments.clear();

		// Build Unicode codepoint -> UTF-8 byte offset table (Twitch emote & gif offsets are codepoint indices).
		std::vector<size_t> cpOffsets;
		cpOffsets.reserve(msg.text.size() + 1);
		for (size_t bytePos = 0; bytePos < msg.text.size(); )
		{
			cpOffsets.push_back(bytePos);
			size_t step = Utf8CharLen(static_cast<unsigned char>(msg.text[bytePos]));
			bytePos = std::min(msg.text.size(), bytePos + step);
		}
		cpOffsets.push_back(msg.text.size());

		struct MediaSpan
		{
			bool isGif = false;
			int startIndex = 0;
			int endIndex = 0;
			size_t sourceIdx = 0;
		};

		std::vector<MediaSpan> spans;
		spans.reserve(msg.emotes.size() + msg.gifs.size());
		for (size_t i = 0; i < msg.emotes.size(); ++i)
		{
			spans.push_back({ false, msg.emotes[i].startIndex, msg.emotes[i].endIndex, i });
		}
		for (size_t i = 0; i < msg.gifs.size(); ++i)
		{
			spans.push_back({ true, msg.gifs[i].startIndex, msg.gifs[i].endIndex, i });
		}
		std::sort(spans.begin(), spans.end(), [](const MediaSpan& a, const MediaSpan& b) {
			if (a.startIndex != b.startIndex) { return a.startIndex < b.startIndex; }
			return a.isGif && !b.isGif;
		});

		const size_t totalCodepoints = cpOffsets.size() - 1;
		size_t currentCp = 0;

		for (const auto& span : spans)
		{
			if (span.startIndex < 0 || span.endIndex < span.startIndex) { continue; }
			size_t startCp = static_cast<size_t>(span.startIndex);
			size_t endCp = static_cast<size_t>(span.endIndex);
			if (startCp < currentCp || startCp >= totalCodepoints) { continue; }
			endCp = std::min(endCp, totalCodepoints - 1);

			if (startCp > currentCp)
			{
				size_t byteStart = cpOffsets[currentCp];
				size_t byteEnd = cpOffsets[startCp];
				AppendTextWithEmojis(msg.segments, msg.text.substr(byteStart, byteEnd - byteStart), msg.bits > 0);
			}

			if (span.isGif)
			{
				const auto& g = msg.gifs[span.sourceIdx];
				size_t byteStart = cpOffsets[startCp];
				size_t byteEnd = cpOffsets[endCp + 1];
				std::string altText = msg.text.substr(byteStart, byteEnd - byteStart);
				msg.segments.push_back(GifSegment{ g.gifId, g.url, std::move(altText) });
			}
			else
			{
				msg.segments.push_back(EmoteSegment{ msg.emotes[span.sourceIdx].imageId });
			}
			currentCp = endCp + 1;
		}

		if (currentCp < totalCodepoints)
		{
			size_t byteStart = cpOffsets[currentCp];
			AppendTextWithEmojis(msg.segments, msg.text.substr(byteStart), msg.bits > 0);
		}
	}
	else
	{
		AppendTextWithEmojis(msg.segments, msg.text, msg.bits > 0);
	}

	if (msg.displayName.empty()) { msg.displayName = msg.username; }
	if (msg.colorHex.empty()) { msg.colorHex = "#FFFFFF"; }
	if (msg.username.empty() || msg.text.empty()) { return std::nullopt; }

	if (IsExactMention(msg.segments))
	{
		msg.cardType = ChatCardType::Mention;
	}

	if (!msg.sourceRoomId.empty() && msg.sourceRoomId != msg.roomId)
	{
		msg.isFromSharedChat = true;
		if (msg.cardType != ChatCardType::Mention)
		{
			msg.cardType = ChatCardType::None;
			msg.headerText.clear();
			msg.messageEffect.clear();
		} 
		RequestSharedChannelInfoAsync(msg.sourceRoomId);
		return msg;
	}

	bool isRaider = false;
	std::string raidSource;
	{
		std::lock_guard<std::mutex> lock(mtx);
		if (std::chrono::steady_clock::now() < activeRaid.expiresAt)
		{
			if (!knownChatters.contains(msg.username))
			{
				confirmedRaiders.insert(msg.username);
			}
			if (confirmedRaiders.contains(msg.username))
			{
				isRaider = true;
				raidSource = activeRaid.raiderChannel;
			}
		}
		knownChatters.insert(msg.username);
	}

	if (msg.firstMsg)
	{
		msg.headerText = isRaider ? ("First Time Chatter From " + raidSource) : "First Time Chatter";
		msg.cardType = ChatCardType::FirstChat;
	}
	else if (isRaider)
	{
		msg.headerText = "Raider From " + raidSource;
		msg.cardType = ChatCardType::Raider;
	}
	else if (msg.returning)
	{
		msg.headerText = "Returning Chatter";
		msg.cardType = ChatCardType::Returning;
	}
	else if (!msg.replyParentUser.empty())
	{
		std::string preview = UnescapeIrcTag(msg.replyParentMsg);
		if (preview.length() > 40) { preview = preview.substr(0, 37) + "..."; }
		msg.headerText = "Replying to @" + msg.replyParentUser + ": " + preview;

		size_t spacePos = msg.text.find(' ');
		if (msg.text.starts_with('@') && spacePos != std::string::npos && spacePos + 1 < msg.text.size())
		{
			const size_t stripLen = spacePos + 1;
			msg.text.erase(0, stripLen);

			if (!msg.segments.empty())
			{
				std::visit([&](auto&& arg) {
					if constexpr (std::is_same_v<std::decay_t<decltype(arg)>, TextSegment>)
					{
						if (arg.text.size() >= stripLen)
						{
							arg.text.erase(0, stripLen);
						}
						else if (arg.text.starts_with('@'))
						{
							size_t segSpace = arg.text.find(' ');
							if (segSpace != std::string::npos) { arg.text.erase(0, segSpace + 1); }
							else { arg.text.clear(); }
						}
					}
				}, msg.segments.front());
			}
		}

		if (Formatting::EqualsIgnoreCaseAscii(msg.replyParentUser, OAuth::ChannelName()))
		{
			msg.cardType = ChatCardType::Mention;
		}
	}

	if (!msg.messageEffect.empty())
	{
		msg.cardType = ChatCardType::Bits;

		std::string effectLabel = "Message Effect • " + FormatEffectName(msg.messageEffect);
		if (msg.headerText.empty())
		{
			msg.headerText = std::move(effectLabel);
		}
		else
		{
			msg.headerText += " • " + effectLabel;
		}
	}

	AutoModAction verdict = EvaluateMessage(msg);

	if (verdict == AutoModAction::Ban)
	{
		BanUser(msg.userId, 0, msg.autoModReason);
		return std::nullopt;
	}
	else if (verdict == AutoModAction::Timeout)
	{
		BanUser(msg.userId, 60, msg.autoModReason);
		return std::nullopt;
	}
	else if (verdict == AutoModAction::Hold)
	{
		DeleteChatMessage(msg.id);
	}

	return msg;
}

bool TwitchBot::IsEmojiCodepoint(uint32_t cp)
{
	return (cp >= 0x1F000 && cp <= 0x1FAFF) ||
		(cp >= 0x2600 && cp <= 0x27BF) ||
		(cp >= 0x2300 && cp <= 0x23FF) ||
		cp == 0x203C || cp == 0x2049 ||
		(cp >= 0x2194 && cp <= 0x21AA) ||
		(cp >= 0x25AA && cp <= 0x25FE) ||
		(cp >= 0x2B05 && cp <= 0x2B55) ||
		cp == 0x3030 || cp == 0x303D ||
		cp == 0x3297 || cp == 0x3299;
}

std::optional<CheerSegment> TwitchBot::TryParseCheermote(std::string_view word)
{
	if (word.size() < 2) { return std::nullopt; }

	size_t digitStart = word.size();
	while (digitStart > 0 && std::isdigit(static_cast<unsigned char>(word[digitStart - 1])))
	{
		--digitStart;
	}

	if (digitStart == 0 || digitStart == word.size())
	{
		return std::nullopt;
	}

	std::string prefix(word.substr(0, digitStart));
	std::transform(prefix.begin(), prefix.end(), prefix.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	std::string_view amountView = word.substr(digitStart);
	int amount = 0;
	auto [ptr, ec] = std::from_chars(amountView.data(), amountView.data() + amountView.size(), amount);
	if (ec != std::errc{} || amount <= 0) { return std::nullopt; }

	std::lock_guard<std::mutex> lock(mtx);
	auto it = cheermotes.find(prefix);
	if (it == cheermotes.end()) { return std::nullopt; }

	for (const auto& tier : it->second)
	{
		if (amount >= tier.minBits)
		{
			return CheerSegment{ tier.url, std::string(amountView), tier.color };
		}
	}

	return std::nullopt;
}

void TwitchBot::AppendTextWithEmojis(std::vector<ChatSegment>& segments, const std::string& text, bool hasBits)
{
	std::string currentText;
	size_t i = 0;

	while (i < text.length())
	{
		if (i == 0 || text[i - 1] == ' ')
		{
			size_t wordEnd = text.find(' ', i);
			if (wordEnd == std::string::npos) { wordEnd = text.length(); }

			std::string_view word(text.data() + i, wordEnd - i);

			if (hasBits)
			{
				if (std::optional<CheerSegment> cheerSeg = TryParseCheermote(word))
				{
					if (!currentText.empty())
					{
						segments.push_back(TextSegment{ currentText });
						currentText.clear();
					}

					segments.push_back(std::move(cheerSeg.value()));
					i = wordEnd;
					continue;
				}
			}

			if (std::optional<ParsedLink> link = TryParseLink(word))
			{
				if (!currentText.empty())
				{
					segments.push_back(TextSegment{ currentText });
					currentText.clear();
				}

				segments.push_back(std::move(link->segment));
				i += link->consumedLen;
				continue;
			}

			if (std::optional<std::string> thirdPartyUrl = Emotes::FindThirdPartyEmote(word))
			{
				if (!currentText.empty())
				{
					segments.push_back(TextSegment{ currentText });
					currentText.clear();
				}

				segments.push_back(EmoteSegment{ std::move(*thirdPartyUrl) });
				i = wordEnd;
				continue;
			}
		}

		unsigned char c = static_cast<unsigned char>(text[i]);
		uint32_t cp = 0;
		size_t charLen = 1;

		if ((c & 0x80) == 0) { cp = c; charLen = 1; }
		else if ((c & 0xE0) == 0xC0 && i + 1 < text.length())
		{
			cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
			charLen = 2;
		}
		else if ((c & 0xF0) == 0xE0 && i + 2 < text.length())
		{
			cp = ((c & 0x0F) << 12) |
				((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
				(static_cast<unsigned char>(text[i + 2]) & 0x3F);
			charLen = 3;
		}
		else if ((c & 0xF8) == 0xF0 && i + 3 < text.length())
		{
			cp = ((c & 0x07) << 18) |
				((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
				((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
				(static_cast<unsigned char>(text[i + 3]) & 0x3F);
			charLen = 4;
		}

		if (cp == 0xFE0F)
		{
			i += charLen;
			continue;
		}

		if (IsEmojiCodepoint(cp))
		{
			if (!currentText.empty())
			{
				segments.push_back(TextSegment{ currentText });
				currentText.clear();
			}

			std::ostringstream oss;
			oss << "emoji_" << std::hex << std::nouppercase << cp;
			segments.push_back(EmoteSegment{ oss.str() });
		}
		else
		{
			currentText.append(text, i, charLen);
		}

		i += charLen;
	}

	if (!currentText.empty())
	{
		segments.push_back(TextSegment{ currentText });
	}
}

bool TwitchBot::IsExactMention(const std::vector<ChatSegment>& segments)
{
	std::string lowerTarget = OAuth::ChannelName();
	if (lowerTarget.empty()) { return false; }
	std::transform(lowerTarget.begin(), lowerTarget.end(), lowerTarget.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	bool isMention = false;

	for (const auto& seg : segments)
	{
		std::visit([&](auto&& arg) {
			using T = std::decay_t<decltype(arg)>;
			if constexpr (std::is_same_v<T, TextSegment>)
			{
				std::string lowerMsg = arg.text;
				std::transform(lowerMsg.begin(), lowerMsg.end(), lowerMsg.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

				size_t pos = 0;
				while ((pos = lowerMsg.find(lowerTarget, pos)) != std::string::npos)
				{
					bool leftOk = (pos == 0) || !std::isalnum(static_cast<unsigned char>(lowerMsg[pos - 1]));

					size_t endPos = pos + lowerTarget.length();
					bool rightOk = (endPos == lowerMsg.length()) || !std::isalnum(static_cast<unsigned char>(lowerMsg[endPos]));

					if (leftOk && rightOk) { isMention = true; break; }

					pos = endPos;
				}
			}
		}, seg);
	}

	return isMention;
}

std::vector<EmotePlacement> TwitchBot::ParseEmotes(const std::string& rawEmotes)
{
	std::vector<EmotePlacement> placements;
	if (rawEmotes.empty()) { return placements; }

	size_t pos = 0;
	while (pos < rawEmotes.length())
	{
		size_t colonPos = rawEmotes.find(':', pos);
		if (colonPos == std::string::npos) { break; }

		std::string emoteId = rawEmotes.substr(pos, colonPos - pos);

		pos = colonPos + 1;

		while (pos < rawEmotes.length())
		{
			size_t dashPos = rawEmotes.find('-', pos);
			size_t commaPos = rawEmotes.find(',', pos);
			size_t slashPos = rawEmotes.find('/', pos);

			size_t endOfPair = std::min(commaPos, slashPos);

			if (endOfPair == std::string::npos)
			{
				endOfPair = rawEmotes.length();
			}

			if (dashPos != std::string::npos && dashPos < endOfPair)
			{
				int startIdx = -1;
				int endIdx = -1;
				auto [p1, ec1] = std::from_chars(rawEmotes.data() + pos, rawEmotes.data() + dashPos, startIdx);
				auto [p2, ec2] = std::from_chars(rawEmotes.data() + dashPos + 1, rawEmotes.data() + endOfPair, endIdx);
				if (ec1 == std::errc{} && ec2 == std::errc{} && startIdx >= 0 && endIdx >= startIdx)
				{
					placements.push_back({ emoteId, startIdx, endIdx });
				}
			}

			if (endOfPair == commaPos) { pos = commaPos + 1; }
			else if (endOfPair == slashPos) { pos = slashPos + 1; break; }
			else { break; }
		}
	}

	std::sort(placements.begin(), placements.end(), [](const EmotePlacement& a, const EmotePlacement& b) {
		return a.startIndex < b.startIndex;
	});

	return placements;
}

std::vector<GifPlacement> TwitchBot::ParseGifs(std::string_view rawGifs)
{
	// Format: <start>-<end>|<gifID>|<gifURL>[,<start>-<end>|<gifID>|<gifURL>...]
	std::vector<GifPlacement> placements;
	if (rawGifs.empty()) { return placements; }

	size_t pos = 0;
	while (pos < rawGifs.size())
	{
		size_t comma = rawGifs.find(',', pos);
		std::string_view entry = (comma == std::string_view::npos)
			? rawGifs.substr(pos)
			: rawGifs.substr(pos, comma - pos);

		size_t pipe1 = entry.find('|');
		if (pipe1 != std::string_view::npos)
		{
			size_t pipe2 = entry.find('|', pipe1 + 1);
			if (pipe2 != std::string_view::npos)
			{
				std::string_view rangePart = entry.substr(0, pipe1);
				std::string_view idPart = entry.substr(pipe1 + 1, pipe2 - pipe1 - 1);
				std::string_view urlPart = entry.substr(pipe2 + 1);

				size_t dash = rangePart.find('-');
				if (dash != std::string_view::npos)
				{
					int startIdx = -1;
					int endIdx = -1;
					auto [p1, ec1] = std::from_chars(rangePart.data(), rangePart.data() + dash, startIdx);
					auto [p2, ec2] = std::from_chars(rangePart.data() + dash + 1, rangePart.data() + rangePart.size(), endIdx);
					std::string url = UnescapeIrcTag(urlPart);

					if (ec1 == std::errc{} && ec2 == std::errc{} &&
						startIdx >= 0 && endIdx >= startIdx &&
						(url.starts_with("https://") || url.starts_with("http://")))
					{
						placements.push_back(GifPlacement{
							UnescapeIrcTag(idPart),
							std::move(url),
							startIdx,
							endIdx
						});
					}
				}
			}
		}

		if (comma == std::string_view::npos) { break; }
		pos = comma + 1;
	}

	std::sort(placements.begin(), placements.end(), [](const GifPlacement& a, const GifPlacement& b) {
		return a.startIndex < b.startIndex;
	});

	return placements;
}

void TwitchBot::ParseState(std::string_view raw, TwitchUser& user)
{
	if (raw.starts_with('@'))
	{
		size_t tagsEnd = raw.find(" :");
		if (tagsEnd == std::string_view::npos) { return; }

		std::string_view tagsStr = raw.substr(1, tagsEnd - 1);

		raw.remove_prefix(tagsEnd + 1);

		size_t pos = 0;
		while (pos < tagsStr.length())
		{
			size_t semi = tagsStr.find(';', pos);
			std::string_view kv = tagsStr.substr(pos, semi - pos);

			size_t eq = kv.find('=');
			if (eq != std::string_view::npos)
			{
				std::string_view key = kv.substr(0, eq);
				std::string_view val = kv.substr(eq + 1);

				//TODO: Hash strings and use switch-case
				if (key == "id") { user.id = val; }
				else if (key == "display-name") { user.displayName = val; }
				else if (key == "color") { user.color = val; }

				else if (key == "mod") { user.mod = (val == "1"); }
				else if (key == "vip") { user.vip = (val == "1"); }
				else if (key == "turbo") { user.turbo = (val == "1"); }
				else if (key == "first-msg") { user.firstMsg = (val == "1"); }
				else if (key == "returning-chatter") { user.returning = (val == "1"); }
				else if (key == "subscriber") { user.subscriber = (val == "1"); }
				else if (key == "badges")
				{
					user.rawBadges = val;

					if (val.find("broadcaster") != std::string_view::npos)
					{
						user.broadcaster = true;
					}
				}

				else if (key == "badge-info") { user.badgeInfo = val; }
			}
			if (semi == std::string_view::npos) { break; }
			pos = semi + 1;
		}
	}

	if (user.color.empty()) { user.color = "#FFFFFF"; }
}

std::optional<ParsedLink> TwitchBot::TryParseLink(std::string_view word)
{
	std::string lowerPrefix;
	size_t prefixLen = std::min<size_t>(word.size(), 8);
	lowerPrefix.reserve(prefixLen);
	for (size_t i = 0; i < prefixLen; ++i)
	{
		lowerPrefix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(word[i]))));
	}

	bool hasScheme = lowerPrefix.starts_with("https://") || lowerPrefix.starts_with("http://");
	bool hasWww = lowerPrefix.starts_with("www.");
	if (!hasScheme && !hasWww) { return std::nullopt; }

	size_t end = word.size();
	while (end > 0)
	{
		char c = word[end - 1];
		if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':' || c == ')' || c == ']' || c == '"') { --end; }
		else { break; }
	}

	std::string_view clean = word.substr(0, end);
	size_t minLen = hasScheme ? 10 : 6;
	if (clean.size() < minLen || clean.find('.') == std::string_view::npos)
	{
		return std::nullopt;
	}

	LinkSegment seg;
	seg.displayText = std::string(clean);
	seg.url = hasScheme ? seg.displayText : ("https://" + seg.displayText);

	return ParsedLink{ std::move(seg), end };
}

std::string TwitchBot::FormatEffectName(std::string_view rawId)
{
	std::string out;
	out.reserve(rawId.size());
	bool capitalizeNext = true;

	for (char ch : rawId)
	{
		if (ch == '-' || ch == '_')
		{
			out.push_back(' ');
			capitalizeNext = true;
		}
		else if (capitalizeNext)
		{
			out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
			capitalizeNext = false;
		}
		else
		{
			out.push_back(ch);
		}
	}
	return out;
}

std::string TwitchBot::NormalizeForSpamCheck(std::string_view input)
{
	std::string out;
	out.reserve(input.size());

	for (size_t i = 0; i < input.size(); ++i)
	{
		unsigned char c = static_cast<unsigned char>(input[i]);

		if (c == 0xD0 && i + 1 < input.size())
		{
			unsigned char next = static_cast<unsigned char>(input[++i]);
			if (next == 0xB0 || next == 0x90) { out.push_back('a'); }
			else if (next == 0xB5 || next == 0x95) { out.push_back('e'); }
			else if (next == 0xBE || next == 0x9E) { out.push_back('o'); }
			else if (next == 0xBA || next == 0x9A) { out.push_back('k'); }
			continue;
		}
		if (c == 0xD1 && i + 1 < input.size())
		{
			unsigned char next = static_cast<unsigned char>(input[++i]);
			if (next == 0x81 || next == 0xA1) { out.push_back('c'); }
			else if (next == 0x80 || next == 0xA0) { out.push_back('p'); }
			else if (next == 0x85 || next == 0xA5) { out.push_back('x'); }
			else if (next == 0x83 || next == 0xA3) { out.push_back('y'); }
			continue;
		}

		if (std::isalnum(c))
		{
			out.push_back(static_cast<char>(std::tolower(c)));
		}
	}
	return out;
}

AutoModAction TwitchBot::EvaluateMessage(ChatMessage& msg)
{
	if (msg.broadcaster || msg.mod || msg.vip || msg.subscriber)
	{
		return AutoModAction::Allow;
	}

	std::string compacted = NormalizeForSpamCheck(msg.text);

	static constexpr std::array<std::string_view, 9> botBanPhrases = {
		"streamboo", "nezhna", "bestviewers", "cheapviewers",
		"buyfollowers", "buyviewers", "twitchprimes", "getviewers",
		"viewerbot"
	};

	for (std::string_view phrase : botBanPhrases)
	{
		if (compacted.find(phrase) != std::string::npos)
		{
			msg.autoModReason = "Bot Phrase (" + std::string(phrase) + ")";
			return AutoModAction::Ban;
		}
	}

	int brailleOrCombiningCount = 0;
	for (size_t i = 0; i + 2 < msg.text.size(); ++i)
	{
		unsigned char b0 = static_cast<unsigned char>(msg.text[i]);
		unsigned char b1 = static_cast<unsigned char>(msg.text[i + 1]);
		if (b0 == 0xE2 && (b1 >= 0xA0 && b1 <= 0xA3))
		{
			++brailleOrCombiningCount;
		}
	}

	if (brailleOrCombiningCount > 15)
	{
		msg.autoModReason = "ASCII / Braille Flood";
		return msg.firstMsg ? AutoModAction::Ban : AutoModAction::Timeout;
	}

	if (msg.firstMsg && msg.gifs.empty())
	{
		static constexpr std::array<std::string_view, 6> linkIndicators = {
			"http://", "https://", "www.", ".com", ".gg/", ".xyz"
		};

		std::string lowerRaw = msg.text;
		std::transform(lowerRaw.begin(), lowerRaw.end(), lowerRaw.begin(),
			[](unsigned char c) { return std::tolower(c); });

		for (std::string_view link : linkIndicators)
		{
			if (lowerRaw.find(link) != std::string::npos)
			{
				msg.autoModReason = "First-Chat Link";
				return AutoModAction::Hold;
			}
		}

		//static constexpr std::array<std::string_view, 5> solicitationPhrases = {
		//	"graphicdesigner", "digitalartist", "checkmydm", "makeoverlays", "customemotes"
		//};
		//
		//for (std::string_view sol : solicitationPhrases)
		//{
		//	if (compacted.find(sol) != std::string::npos)
		//	{
		//		msg.autoModReason = "Suspected Solicitation";
		//		return AutoModAction::Hold;
		//	}
		//}
	}

	return AutoModAction::Allow;
}

