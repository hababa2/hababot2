#pragma once

#include "json.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <optional>
#include <thread>

enum class AuthState
{
	NotConnected,
	WaitingForBrowser,
	Connected,
	Failed
};

enum class RewardCreateState
{
	Idle,
	Creating,
	Success,
	Error
};

class OAuth
{
public:
	static bool TryRestoreSession();
	static void StartOAuthFlow();
	static void CancelOAuthFlow();
	static void Shutdown();

	static std::string GetOAuthUrl();
	static std::string GetAuthError();
	static void OpenAuthUrlInBrowser();
	static void Reconnect();

	static bool Valid();
	static const std::string& BroadcasterId();
	static const std::string& ClientId();
	static const std::string& AccessToken();
	static const std::string& ChannelName();
	
	static std::atomic<AuthState> authState;

private:
	static std::optional<std::string> CatchOAuthToken();
	static bool ValidateAndExtractUserData();
	static void SetAuthError(const std::string& msg);
	static bool HasAllRequiredScopes(const nlohmann::json& validateJson);

	static std::string GetEarlyBirdCreateStatus();
	static void CreateEarlyBirdRewardAsync(int cost);
	static void SetEarlyBirdStatus(RewardCreateState state, std::string msg);

	static std::string channelName;
	static std::string broadcasterId;
	static std::string clientId;

	static std::mutex errorMtx;
	static std::string authErrorMessage;

	static std::thread oauthThread;
	static std::atomic<bool> cancelRequested;
	static std::atomic<bool> needsReauth;

	static std::mutex earlyBirdStatusMtx;
	static std::string earlyBirdCreateStatus;
	static std::atomic<RewardCreateState> earlyBirdCreateState;

	friend class Config;
	friend class TwitchBot;
};