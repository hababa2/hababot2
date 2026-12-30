#pragma once

#include "json.hpp"

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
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
	enum class ValidationResult
	{
		Valid,
		Unauthorized,
		NetworkError
	};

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
	static std::string BroadcasterId();
	static std::string ClientId();
	static std::string AccessToken();
	static std::string ChannelName();

	static std::atomic<AuthState> authState;

private:
	static std::string GenerateRandomHex(size_t numBytes);
	static std::optional<std::string> CatchOAuthToken(const std::string& expectedState, const std::string& csrfToken);
	static ValidationResult ValidateAndExtractUserData();
	static void SetAuthError(const std::string& msg);
	static bool HasAllRequiredScopes(const nlohmann::json& validateJson);

	static std::string GetEarlyBirdCreateStatus();
	static void CreateEarlyBirdRewardAsync(int cost);
	static void SetEarlyBirdStatus(RewardCreateState state, std::string msg);

	static std::mutex identityMtx;
	static std::string channelName;
	static std::string broadcasterId;
	static std::string clientId;
	static std::string pendingState;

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
