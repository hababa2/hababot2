#include "ui/Window.hpp"

#include "media/Badges.hpp"
#include "media/Emotes.hpp"
#include "core/Config.hpp"
#include "core/Paths.hpp"
#include "ui/Theme.hpp"

#include "../../resource.h"

#include "json.hpp"
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"

#include <iostream>
#include <fstream>

#include <d3d11.h>

#define VC_EXTRALEAN
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <commdlg.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "ole32.lib")

unsigned long Window::style = 0;
int Window::titleBarExtraWidth = 0;

HINSTANCE__* Window::instance = nullptr;
HWND__* Window::hWnd = nullptr;
HICON__* Window::arrow = nullptr;

std::atomic<bool> Window::running{ false };
bool Window::resizing = false;
bool Window::minimised = false;

std::function<void()> Window::renderCallback;
bool Window::inModalRender = false;

ID3D11Device* Window::pd3dDevice = nullptr;
ID3D11DeviceContext* Window::pd3dDeviceContext = nullptr;
IDXGISwapChain* Window::pSwapChain = nullptr;
ID3D11RenderTargetView* Window::mainRenderTargetView = nullptr;

constexpr UINT_PTR ResizeTimerId = 1;
constexpr LPCWSTR ClassName = L"Hababot2";

namespace
{
	std::wstring Utf8ToWide(const std::string& utf8)
	{
		if (utf8.empty()) { return {}; }
		int sizeNeeded = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (sizeNeeded <= 0) { return {}; }
		std::wstring wide(static_cast<size_t>(sizeNeeded), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), sizeNeeded);
		return wide;
	}

	std::string WideToUtf8(const wchar_t* wide)
	{
		if (!wide || !*wide) { return {}; }
		int sizeNeeded = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
		if (sizeNeeded <= 1) { return {}; }
		std::string utf8(static_cast<size_t>(sizeNeeded - 1), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), sizeNeeded, nullptr, nullptr);
		return utf8;
	}
}

bool Window::Initialize()
{
	ImGui_ImplWin32_EnableDpiAwareness();

	instance = GetModuleHandleW(nullptr);
	arrow = LoadCursorW(nullptr, IDC_ARROW);
	style = WS_POPUP | WS_VISIBLE | WS_MINIMIZEBOX;

	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(WNDCLASSEXW);
	wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WindowsMessageProc;
	wc.hInstance = instance;
	wc.hIcon = LoadIcon(instance, MAKEINTRESOURCE(IDI_ICON));
	wc.hCursor = nullptr;
	wc.hbrBackground = nullptr;
	wc.lpszMenuName = ClassName;
	wc.lpszClassName = ClassName;
	wc.hIconSm = LoadIconW(instance, MAKEINTRESOURCE(IDI_ICON));

	RegisterClassExW(&wc);

	DWORD exStyle = WS_EX_APPWINDOW | (Config::data.window.alwaysOnTop ? WS_EX_TOPMOST : 0);
	hWnd = CreateWindowExW(exStyle, ClassName, ClassName, style,
		100, 100, 600, 600, nullptr, nullptr, instance, nullptr);

	if (!hWnd)
	{
		running = false;
		return false;
	}

	MARGINS margins = { -1, -1, -1, -1 };
	DwmExtendFrameIntoClientArea(hWnd, &margins);

	COLORREF borderColor = DWMWA_COLOR_NONE;
	DwmSetWindowAttribute(hWnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));

	if (!LoadWindowPlacement())
	{
		ShowWindow(hWnd, SW_SHOW);
	}
	UpdateWindow(hWnd);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.ConfigDpiScaleFonts = true;
	io.ConfigDpiScaleViewports = true;
	io.ConfigWindowsMoveFromTitleBarOnly = true;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_ViewportsEnable;
	ImGui::StyleColorsDark();
	Theme::Initialize(Config::data.themeName);

	float initialScale = ImGui_ImplWin32_GetDpiScaleForHwnd(hWnd);

	ImGuiStyle& style = ImGui::GetStyle();
	style.ScaleAllSizes(initialScale);
	style.FontScaleDpi = initialScale;

	ImGui_ImplWin32_Init(hWnd);
	if (!CreateDeviceD3D())
	{
		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext();
		DestroyWindow(hWnd);
		hWnd = nullptr;
		UnregisterClassW(ClassName, instance);
		running = false;
		return false;
	}
	ImGui_ImplDX11_Init(pd3dDevice, pd3dDeviceContext);

	running = true;
	return true;
}

void Window::Shutdown()
{
	ImGui_ImplDX11_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();

	if (mainRenderTargetView)
	{
		mainRenderTargetView->Release();
		mainRenderTargetView = nullptr;
	}
	if (pSwapChain)
	{
		pSwapChain->Release();
		pSwapChain = nullptr;
	}
	if (pd3dDeviceContext)
	{
		pd3dDeviceContext->ClearState();
		pd3dDeviceContext->Flush();
		pd3dDeviceContext->Release();
		pd3dDeviceContext = nullptr;
	}
	if (pd3dDevice)
	{
		pd3dDevice->Release();
		pd3dDevice = nullptr;
	}

	if (hWnd)
	{
		DestroyWindow(hWnd);
		hWnd = nullptr;
	}

	UnregisterClassW(ClassName, instance);
}

bool Window::Update()
{
	MSG msg;
	while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
	{
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
		if (msg.message == WM_QUIT)
		{
			running = false;
		}
	}

	if (!running) { return false; }

	ImGui_ImplDX11_NewFrame();
	ImGui_ImplWin32_NewFrame();

	return running;
}

void Window::Render()
{
	if (mainRenderTargetView != nullptr)
	{
		const float clearColorWithAlpha[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		pd3dDeviceContext->OMSetRenderTargets(1, &mainRenderTargetView, nullptr);
		pd3dDeviceContext->ClearRenderTargetView(mainRenderTargetView, clearColorWithAlpha);

		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		ImGui::UpdatePlatformWindows();
		ImGui::RenderPlatformWindowsDefault();

		pSwapChain->Present(resizing ? 0 : 1, 0);
	}
}

void Window::RenderModalFrame()
{
	if (inModalRender || !running || !renderCallback || !pd3dDevice) { return; }

	inModalRender = true;
	ImGui_ImplDX11_NewFrame();
	ImGui_ImplWin32_NewFrame();
	renderCallback();
	inModalRender = false;
}

bool Window::CreateDeviceD3D()
{
	DXGI_SWAP_CHAIN_DESC sd;
	ZeroMemory(&sd, sizeof(sd));
	sd.BufferCount = 2;
	sd.BufferDesc.Width = 0;
	sd.BufferDesc.Height = 0;
	sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.BufferDesc.RefreshRate.Numerator = 60;
	sd.BufferDesc.RefreshRate.Denominator = 1;
	sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = hWnd;
	sd.SampleDesc.Count = 1;
	sd.SampleDesc.Quality = 0;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	UINT createDeviceFlags = 0;
	D3D_FEATURE_LEVEL featureLevel;
	const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0, };

	HRESULT hr = D3D11CreateDeviceAndSwapChain(
		nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
		featureLevelArray, 2, D3D11_SDK_VERSION,
		&sd, &pSwapChain, &pd3dDevice, &featureLevel, &pd3dDeviceContext);
	if (hr == DXGI_ERROR_UNSUPPORTED)
	{
		hr = D3D11CreateDeviceAndSwapChain(
			nullptr, D3D_DRIVER_TYPE_WARP, nullptr, createDeviceFlags,
			featureLevelArray, 2, D3D11_SDK_VERSION,
			&sd, &pSwapChain, &pd3dDevice, &featureLevel, &pd3dDeviceContext);
	}
	if (FAILED(hr) || !pSwapChain || !pd3dDevice || !pd3dDeviceContext)
	{
		std::cerr << "[Window] D3D11CreateDeviceAndSwapChain failed (hr=0x" << std::hex << hr << std::dec << ")\n";
		std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
		errLog << "[Window] D3D11CreateDeviceAndSwapChain failed (hr=0x" << std::hex << hr << std::dec << ")\n";
		return false;
	}

	ID3D11Texture2D* pBackBuffer = nullptr;
	hr = pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
	if (FAILED(hr) || !pBackBuffer)
	{
		std::cerr << "[Window] SwapChain::GetBuffer failed (hr=0x" << std::hex << hr << std::dec << ")\n";
		return false;
	}

	hr = pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &mainRenderTargetView);
	pBackBuffer->Release();
	if (FAILED(hr) || !mainRenderTargetView)
	{
		std::cerr << "[Window] CreateRenderTargetView failed (hr=0x" << std::hex << hr << std::dec << ")\n";
		return false;
	}

	Badges::Initialize(pd3dDevice);
	Emotes::Initialize(pd3dDevice);
	return true;
}

void Window::Close()
{
	running = false;
}

void Window::Minimize()
{
	if (!hWnd) { return; }
	ShowWindow(hWnd, SW_MINIMIZE);
}

bool Window::Resizing()
{
	return resizing;
}

bool Window::Minimized()
{
	return minimised;
}

void Window::SaveWindowPlacement()
{
	if (!hWnd) { return; }

	WINDOWPLACEMENT wp{};
	wp.length = sizeof(WINDOWPLACEMENT);

	if (GetWindowPlacement(hWnd, &wp))
	{
		Config::data.window.left = wp.rcNormalPosition.left;
		Config::data.window.top = wp.rcNormalPosition.top;
		Config::data.window.right = wp.rcNormalPosition.right;
		Config::data.window.bottom = wp.rcNormalPosition.bottom;
		Config::data.window.showCmd = wp.showCmd;
		Config::data.window.hasSavedPlacement = true;

		Config::Save();
	}
}

bool Window::LoadWindowPlacement()
{
	if (!Config::data.window.hasSavedPlacement) { return false; }

	RECT rc{};
	rc.left = Config::data.window.left;
	rc.top = Config::data.window.top;
	rc.right = Config::data.window.right;
	rc.bottom = Config::data.window.bottom;

	const LONG width = rc.right - rc.left;
	const LONG height = rc.bottom - rc.top;
	if (width < 200 || height < 200 || width > 16384 || height > 16384)
	{
		return false;
	}

	const UINT targetShowCmd = (Config::data.window.showCmd == SW_SHOWMAXIMIZED)
		? SW_SHOWMAXIMIZED
		: SW_SHOWNORMAL;

	if (!MonitorFromRect(&rc, MONITOR_DEFAULTTONULL))
	{
		HMONITOR nearest = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
		if (!nearest) { return false; }

		MONITORINFO mi{};
		mi.cbSize = sizeof(mi);
		if (!GetMonitorInfoW(nearest, &mi)) { return false; }

		const RECT& work = mi.rcWork;
		const LONG clampedW = std::min(width, std::max<LONG>(200, work.right - work.left));
		const LONG clampedH = std::min(height, std::max<LONG>(200, work.bottom - work.top));
		const int x = work.left + ((work.right - work.left) - clampedW) / 2;
		const int y = work.top + ((work.bottom - work.top) - clampedH) / 2;

		SetWindowPos(hWnd, nullptr, x, y, clampedW, clampedH, SWP_NOZORDER | SWP_SHOWWINDOW);
		ShowWindow(hWnd, targetShowCmd);
		return true;
	}

	WINDOWPLACEMENT wp{};
	wp.length = sizeof(WINDOWPLACEMENT);
	GetWindowPlacement(hWnd, &wp);

	wp.rcNormalPosition = rc;
	wp.showCmd = targetShowCmd;

	if (!SetWindowPlacement(hWnd, &wp))
	{
		return false;
	}

	ShowWindow(hWnd, targetShowCmd);
	return true;
}

void Window::SetAlwaysOnTop(bool enabled)
{
	if (!hWnd) { return; }

	SetWindowPos(
		hWnd,
		enabled ? HWND_TOPMOST : HWND_NOTOPMOST,
		0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
	);
}

void Window::EnableNativeTitleBarDrag(void* platformHandle, int headerButtonsWidthPx, bool saveQueueBounds, bool allowResize, bool saveChatterBounds)
{
	HWND hwnd = static_cast<HWND>(platformHandle);
	if (!hwnd) { return; }

	SetPropW(hwnd, L"HababotHeaderBtnsW", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(headerButtonsWidthPx)));
	SetPropW(hwnd, L"HababotSaveQueueBounds", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(saveQueueBounds ? 1 : 0)));
	SetPropW(hwnd, L"HababotSaveChatterBounds", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(saveChatterBounds ? 1 : 0)));
	SetPropW(hwnd, L"HababotAllowResize", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(allowResize ? 1 : 0)));

	if (GetPropW(hwnd, L"HababotOrigWndProc") == nullptr)
	{
		WNDPROC prevProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(CustomViewportWndProc)));

		if (prevProc && prevProc != CustomViewportWndProc)
		{
			SetPropW(hwnd, L"HababotOrigWndProc", reinterpret_cast<HANDLE>(prevProc));
		}

		LONG_PTR winStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
		if ((winStyle & WS_MINIMIZEBOX) == 0)
		{
			SetWindowLongPtrW(hwnd, GWL_STYLE, winStyle | WS_MINIMIZEBOX);
		}

		MARGINS margins = { -1, -1, -1, -1 };
		DwmExtendFrameIntoClientArea(hwnd, &margins);

		SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	}
}

void Window::SetTitleBarExtraWidth(int extraPx)
{
	titleBarExtraWidth = std::max(0, extraPx);
}

void Window::MinimizeWindow(void* platformHandle)
{
	HWND targetHwnd = static_cast<HWND>(platformHandle);
	if (targetHwnd)
	{
		ShowWindow(targetHwnd, SW_MINIMIZE);
	}
}

void Window::BringToFront()
{
	if (!hWnd) { return; }
	if (IsIconic(hWnd)) { ShowWindow(hWnd, SW_RESTORE); }
	SetForegroundWindow(hWnd);
}

void Window::SetRenderCallback(std::function<void()> callback)
{
	renderCallback = std::move(callback);
}

std::string Window::OpenFileBrowser()
{
	std::wstring fileBuf(4096, L'\0');

	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(OPENFILENAMEW);
	ofn.hwndOwner = hWnd;
	ofn.lpstrFile = fileBuf.data();
	ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
	ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
	ofn.nFilterIndex = 1;
	ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

	if (GetOpenFileNameW(&ofn) == TRUE)
	{
		std::string selectedPath = WideToUtf8(fileBuf.c_str());
		std::replace(selectedPath.begin(), selectedPath.end(), '\\', '/');
		return selectedPath;
	}

	return "";
}

std::string Window::OpenFolderBrowser()
{
	std::string result;

	HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE)
	{
		return result;
	}

	IFileOpenDialog* pDialog = nullptr;
	HRESULT hr = CoCreateInstance(
		CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
		IID_IFileOpenDialog, reinterpret_cast<void**>(&pDialog));

	if (SUCCEEDED(hr) && pDialog)
	{
		DWORD options = 0;
		if (SUCCEEDED(pDialog->GetOptions(&options)))
		{
			pDialog->SetOptions(options | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
		}

		if (SUCCEEDED(pDialog->Show(hWnd)))
		{
			IShellItem* pItem = nullptr;
			if (SUCCEEDED(pDialog->GetResult(&pItem)) && pItem)
			{
				PWSTR pszPath = nullptr;
				if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath)
				{
					int sizeNeeded = WideCharToMultiByte(CP_UTF8, 0, pszPath, -1, nullptr, 0, nullptr, nullptr);
					if (sizeNeeded > 1)
					{
						result.resize(sizeNeeded - 1);
						WideCharToMultiByte(CP_UTF8, 0, pszPath, -1, result.data(), sizeNeeded, nullptr, nullptr);
						std::replace(result.begin(), result.end(), '\\', '/');
					}
					CoTaskMemFree(pszPath);
				}
				pItem->Release();
			}
		}
		pDialog->Release();
	}

	if (SUCCEEDED(hrInit))
	{
		CoUninitialize();
	}

	return result;
}

std::optional<std::filesystem::path> Window::PickImageFile()
{
	wchar_t fileBuf[MAX_PATH]{};

	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hWnd;
	ofn.lpstrFilter = L"Image Files (*.png;*.jpg;*.jpeg)\0*.png;*.jpg;*.jpeg\0All Files (*.*)\0*.*\0";
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = MAX_PATH;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

	if (GetOpenFileNameW(&ofn))
	{
		return std::filesystem::path(fileBuf);
	}
	return std::nullopt;
}

std::optional<std::filesystem::path> Window::PickThemeExportFile(const std::string& defaultStem)
{
	wchar_t fileBuf[4096]{};
	std::wstring initial = Utf8ToWide(defaultStem);
	initial += L".json";
	wcsncpy_s(fileBuf, initial.c_str(), _TRUNCATE);

	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hWnd;
	ofn.lpstrFilter = L"Hababot2 Theme (*.json)\0*.json\0All Files (*.*)\0*.*\0";
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
	ofn.lpstrDefExt = L"json";
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

	if (GetSaveFileNameW(&ofn))
	{
		return std::filesystem::path(fileBuf);
	}
	return std::nullopt;
}

std::optional<std::filesystem::path> Window::PickThemeImportFile()
{
	wchar_t fileBuf[4096]{};

	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hWnd;
	ofn.lpstrFilter = L"Hababot2 Theme (*.json)\0*.json\0All Files (*.*)\0*.*\0";
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

	if (GetOpenFileNameW(&ofn))
	{
		return std::filesystem::path(fileBuf);
	}
	return std::nullopt;
}

void Window::OpenUrl(std::string url)
{
	auto startsWithIgnoreCase = [](std::string_view s, std::string_view prefix) {
		if (s.size() < prefix.size()) { return false; }
		for (size_t i = 0; i < prefix.size(); ++i)
		{
			if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
			{
				return false;
			}
		}
		return true;
	};

	if (!startsWithIgnoreCase(url, "https://") && !startsWithIgnoreCase(url, "http://"))
	{
		return;
	}

	std::wstring wideUrl = Utf8ToWide(url);
	if (!wideUrl.empty())
	{
		ShellExecuteW(nullptr, L"open", wideUrl.c_str(), nullptr, nullptr, SW_SHOW);
	}
}

ID3D11Device* Window::GetDevice()
{
	return pd3dDevice;
}

ID3D11DeviceContext* Window::GetContext()
{
	return pd3dDeviceContext;
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

LRESULT __stdcall Window::WindowsMessageProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) { return true; }

	switch (msg)
	{
	case WM_CREATE: {} return 0;
	case WM_QUIT:
	case WM_CLOSE: {
		SaveWindowPlacement();
		running = false;
	} return 0;
	case WM_DESTROY: {
		running = false;
		PostQuitMessage(0);
	} return 0;
	case WM_ERASEBKGND: {} return 1;
	case WM_ENTERSIZEMOVE: {
		resizing = true;
		SetTimer(hWnd, ResizeTimerId, 16, nullptr);
	} return 0;
	case WM_EXITSIZEMOVE:
	{
		KillTimer(hWnd, ResizeTimerId);
		resizing = false;
		SaveWindowPlacement();
	} return 0;
	case WM_TIMER: {
		if (wParam == ResizeTimerId)
		{
			RenderModalFrame();
			return 0;
		}
	} break;
	case WM_SIZE: {
		switch (wParam)
		{
		case SIZE_MINIMIZED: {
			minimised = true;
		} return 0;
		case SIZE_RESTORED:
		case SIZE_MAXIMIZED: {
			minimised = false;
		} break;
		}

		UINT width = static_cast<UINT>(LOWORD(lParam));
		UINT height = static_cast<UINT>(HIWORD(lParam));

		if (pSwapChain != nullptr && pd3dDeviceContext != nullptr && width > 0 && height > 0)
		{
			pd3dDeviceContext->OMSetRenderTargets(0, nullptr, nullptr);
			if (mainRenderTargetView)
			{
				mainRenderTargetView->Release();
				mainRenderTargetView = nullptr;
			}

			HRESULT hr = pSwapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
			if (SUCCEEDED(hr))
			{
				ID3D11Texture2D* pBackBuffer = nullptr;
				if (SUCCEEDED(pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer)
				{
					pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &mainRenderTargetView);
					pBackBuffer->Release();
				}
			}
		}

		if (resizing)
		{
			RenderModalFrame();
		}
	} return 0;
	case WM_SIZING: {
	} return 1;
	case WM_DPICHANGED: {
		const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
		SetWindowPos(
			hWnd, nullptr,
			suggested->left, suggested->top,
			suggested->right - suggested->left,
			suggested->bottom - suggested->top,
			SWP_NOZORDER | SWP_NOACTIVATE
		);
	} return 0;
	case WM_KEYDOWN: {
	} return 0;
	case WM_NCHITTEST: {
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };

		RECT rc;
		GetWindowRect(hWnd, &rc);

		const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(hWnd);
		const int borderThickness = static_cast<int>(std::lround(8.0f * dpiScale));

		if (pt.x < rc.left + borderThickness && pt.y < rc.top + borderThickness) { return HTTOPLEFT; }
		if (pt.x > rc.right - borderThickness && pt.y < rc.top + borderThickness) { return HTTOPRIGHT; }
		if (pt.x < rc.left + borderThickness && pt.y > rc.bottom - borderThickness) { return HTBOTTOMLEFT; }
		if (pt.x > rc.right - borderThickness && pt.y > rc.bottom - borderThickness) { return HTBOTTOMRIGHT; }

		if (pt.x < rc.left + borderThickness) { return HTLEFT; }
		if (pt.x > rc.right - borderThickness) { return HTRIGHT; }
		if (pt.y < rc.top + borderThickness) { return HTTOP; }
		if (pt.y > rc.bottom - borderThickness) { return HTBOTTOM; }

		POINT clientPt = pt;
		ScreenToClient(hWnd, &clientPt);

		const int titleBarHeight = static_cast<int>(std::lround(32.0f * dpiScale));
		const int titleBarButtonsWidth = titleBarExtraWidth;

		if (clientPt.y >= 0 && clientPt.y < titleBarHeight)
		{
			if (pt.x >= rc.right - titleBarButtonsWidth) { return HTCLIENT; }

			if (ImGui::GetCurrentContext() != nullptr)
			{
				if (ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive()) { return HTCLIENT; }
			}

			return HTCAPTION;
		}

	} return HTCLIENT;
	case WM_SETCURSOR: {
		switch (LOWORD(lParam))
		{
		case HTCLIENT: { SetCursor(arrow); } return 1;
		default: break;
		}
	} break;
	}

	return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK Window::CustomViewportWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	WNDPROC origProc = reinterpret_cast<WNDPROC>(GetPropW(hwnd, L"HababotOrigWndProc"));

	switch (msg)
	{
	case WM_ERASEBKGND: {} return 1;
	case WM_NCDESTROY: {
		KillTimer(hwnd, ResizeTimerId);

		if (origProc)
		{
			SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origProc));
		}
		RemovePropW(hwnd, L"HababotOrigWndProc");
		RemovePropW(hwnd, L"HababotHeaderBtnsW");
		RemovePropW(hwnd, L"HababotSaveQueueBounds");
		RemovePropW(hwnd, L"HababotSaveChatterBounds");
		RemovePropW(hwnd, L"HababotAllowResize");
		return origProc ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
	}
	case WM_SIZE: {
		LRESULT res = origProc ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
		if (Window::resizing && wParam != SIZE_MINIMIZED)
		{
			Window::RenderModalFrame();
		}
		return res;
	}
	case WM_ENTERSIZEMOVE: {
		Window::resizing = true;
		SetTimer(hwnd, ResizeTimerId, 16, nullptr);
	} break;
	case WM_EXITSIZEMOVE: {
		KillTimer(hwnd, ResizeTimerId);
		Window::resizing = false;

		if (GetPropW(hwnd, L"HababotSaveQueueBounds") != nullptr)
		{
			RECT rc{};
			if (GetWindowRect(hwnd, &rc))
			{
				Config::data.window.queueWinX = rc.left;
				Config::data.window.queueWinY = rc.top;
				Config::data.window.queueWinW = rc.right - rc.left;
				Config::data.window.queueWinH = rc.bottom - rc.top;
				Config::data.window.hasSavedQueueBounds = true;
				Config::Save();
			}
		}
		else if (GetPropW(hwnd, L"HababotSaveChatterBounds") != nullptr)
		{
			RECT rc{};
			if (GetWindowRect(hwnd, &rc))
			{
				Config::data.window.chatterWinX = rc.left;
				Config::data.window.chatterWinY = rc.top;
				Config::data.window.chatterWinW = rc.right - rc.left;
				Config::data.window.chatterWinH = rc.bottom - rc.top;
				Config::data.window.hasSavedChatterBounds = true;
				Config::Save();
			}
		}
	} break;
	case WM_TIMER: {
		if (wParam == ResizeTimerId)
		{
			Window::RenderModalFrame();
			return 0;
		}
	} break;
	case WM_NCHITTEST: {
		LRESULT baseHit = origProc ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
		if (baseHit == HTTRANSPARENT) { return HTTRANSPARENT; }

		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);

		RECT rc;
		GetClientRect(hwnd, &rc);

		const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
		const int border = static_cast<int>(std::lround(8.0f * dpiScale));
		const int titleBarHeight = static_cast<int>(std::lround(32.0f * dpiScale));

		INT_PTR rawBtnsW = reinterpret_cast<INT_PTR>(GetPropW(hwnd, L"HababotHeaderBtnsW"));
		float baseBtnsW = (rawBtnsW > 0) ? static_cast<float>(rawBtnsW) : 120.0f;
		const int headerBtnsWidth = static_cast<int>(std::lround(baseBtnsW * dpiScale));

		const bool allowResize = GetPropW(hwnd, L"HababotAllowResize") != nullptr;
		if (allowResize)
		{
			if (pt.x < border && pt.y < border) { return HTTOPLEFT; }
			if (pt.x > rc.right - border && pt.y < border) { return HTTOPRIGHT; }
			if (pt.x < border && pt.y > rc.bottom - border) { return HTBOTTOMLEFT; }
			if (pt.x > rc.right - border && pt.y > rc.bottom - border) { return HTBOTTOMRIGHT; }
			if (pt.x < border) { return HTLEFT; }
			if (pt.x > rc.right - border) { return HTRIGHT; }
			if (pt.y < border) { return HTTOP; }
			if (pt.y > rc.bottom - border) { return HTBOTTOM; }
		}

		if (pt.y >= 0 && pt.y < titleBarHeight && pt.x < rc.right - headerBtnsWidth)
		{
			return HTCAPTION;
		}
	} return HTCLIENT;
	}

	return origProc ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}