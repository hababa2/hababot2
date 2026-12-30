#pragma once

#include <atomic>
#include <optional>
#include <functional>
#include <filesystem>
#include <string>

struct HINSTANCE__;
struct HICON__;
struct HWND__;

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;
struct ID3D11RenderTargetView;

class Window
{
public:
	static bool Initialize();
	static void Shutdown();
	static bool Update();
	static void Render();
	static void RenderModalFrame();

	static void Close();
	static void Minimize();
	static bool Resizing();
	static bool Minimized();
	static void SaveWindowPlacement();
	static bool LoadWindowPlacement();
	static void SetAlwaysOnTop(bool enabled);
	static void SetRenderCallback(std::function<void()> callback);
	static void EnableNativeTitleBarDrag(void* platformHandle, int headerButtonsWidthPx = 120, bool saveQueueBounds = true, bool allowResize = true, bool saveChatterBounds = false);
	static void SetTitleBarExtraWidth(int extraPx);
	static void MinimizeWindow(void* platformHandle);
	static void BringToFront();

	static std::string OpenFileBrowser();
	static std::string OpenFolderBrowser();
	static std::optional<std::filesystem::path> PickImageFile();
	static std::optional<std::filesystem::path> PickThemeExportFile(const std::string& defaultStem);
	static std::optional<std::filesystem::path> PickThemeImportFile();
	static void OpenUrl(std::string url);

	static ID3D11Device* GetDevice();
	static ID3D11DeviceContext* GetContext();

	static bool resizing;
	
private:
	static bool CreateDeviceD3D();
	static long long __stdcall WindowsMessageProc(HWND__* hWnd, unsigned int msg, unsigned long long wParam, long long lParam);
	static long long __stdcall CustomViewportWndProc(HWND__* hWnd, unsigned int msg, unsigned long long wParam, long long lParam);

	static unsigned long style;
	static int titleBarExtraWidth;

	static HINSTANCE__* instance;
	static HWND__* hWnd;
	static HICON__* arrow;

	static std::atomic<bool> running;
	static bool minimised;

	static std::function<void()> renderCallback;
	static bool inModalRender;

	static ID3D11Device* pd3dDevice;
	static ID3D11DeviceContext* pd3dDeviceContext;
	static IDXGISwapChain* pSwapChain;
	static ID3D11RenderTargetView* mainRenderTargetView;
};