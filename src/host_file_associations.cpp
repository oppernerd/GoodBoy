#include "host_file_associations.h"

#ifdef _WIN32
#include "host_icon_ids.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <vector>

namespace host_file_associations
{
namespace
{
	struct rom_type
	{
		const wchar_t* extension;
		const wchar_t* progid;
		const wchar_t* description;
		int icon_id;
	};
	constexpr rom_type roms[] = {
		{L".gb", L"GoodBoy.GameBoyROM.1", L"Game Boy ROM", GOODBOY_ICON_GB_ROM},
		{L".gbc", L"GoodBoy.GameBoyColorROM.1", L"Game Boy Color ROM", GOODBOY_ICON_GBC_ROM},
	};
	constexpr wchar_t classes[] = L"Software\\Classes\\";
	constexpr wchar_t capabilities[] = L"Software\\GoodBoy\\Capabilities";
	constexpr wchar_t registered_apps[] = L"Software\\RegisteredApplications";

	std::wstring executable_path()
	{
		// Unicode, absolute path to this build, not the working directory.
		for (DWORD capacity = 260; ; capacity = (capacity < 16384 ? capacity * 2 : 32768))
		{
			std::vector<wchar_t> path(capacity);
			const DWORD length = GetModuleFileNameW(nullptr, path.data(), capacity);
			if (!length) return {};
			if (length < capacity) return std::wstring(path.data(), length);
			if (capacity == 32768) return {};
		}
	}

	LSTATUS write_value(const std::wstring& path, const wchar_t* name,
		DWORD type, const BYTE* data, DWORD size)
	{
		HKEY key = nullptr;
		auto result = RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr,
			REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
		if (result != ERROR_SUCCESS) return result;
		result = RegSetValueExW(key, name, 0, type, data, size);
		RegCloseKey(key);
		return result;
	}

	LSTATUS write_string(const std::wstring& path, const wchar_t* name,
		const std::wstring& value)
	{
		return write_value(path, name, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
			static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
	}

	void refresh_shell()
	{
		SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
	}

	std::string registry_error(const char* operation, LSTATUS result)
	{
		return std::string(operation) + " failed (Windows error " +
			std::to_string(result) + "). Some entries may have changed; retry or remove the registration.";
	}

	bool missing(LSTATUS result)
	{
		return result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
	}
}

std::string register_roms()
{
	const auto path = executable_path();
	if (path.empty()) return "Could not determine the GoodBoy executable path.";
	const auto quoted = L"\"" + path + L"\"";
	const auto command = quoted + L" \"%1\"";
	// Launch through the existing single positional ROM argument.
	// Publish the handler commands before advertising the associations.
	LSTATUS status = ERROR_SUCCESS;
	for (const auto& rom : roms)
	{
		const auto key = std::wstring(classes) + rom.progid;
		if ((status = write_string(key, nullptr, rom.description)) != ERROR_SUCCESS ||
			(status = write_string(key + L"\\DefaultIcon", nullptr, quoted + L",-" + std::to_wstring(rom.icon_id))) != ERROR_SUCCESS ||
			(status = write_string(key + L"\\shell\\open\\command", nullptr, command)) != ERROR_SUCCESS ||
			(status = write_string(std::wstring(capabilities) + L"\\FileAssociations",
				rom.extension, rom.progid)) != ERROR_SUCCESS)
			break;
	}
	if (status == ERROR_SUCCESS)
		status = write_string(capabilities, L"ApplicationName", L"GoodBoy");
	if (status == ERROR_SUCCESS)
		status = write_string(capabilities, L"ApplicationDescription", L"Game Boy and Game Boy Color emulator");
	if (status == ERROR_SUCCESS)
		for (const auto& rom : roms)
		{
			status = write_value(std::wstring(classes) + rom.extension + L"\\OpenWithProgids",
				rom.progid, REG_NONE, nullptr, 0);
			if (status != ERROR_SUCCESS) break;
		}
	if (status == ERROR_SUCCESS)
		status = write_string(registered_apps, L"GoodBoy", capabilities);
	refresh_shell();
	if (status != ERROR_SUCCESS) return registry_error("Registration", status);
	return "GoodBoy is registered for .gb and .gbc. Choose GoodBoy in Windows default apps or Open with.";
}

std::string unregister_roms()
{
	// Delete only our own values in shared keys and our private ProgIDs.
	// Never delete an extension's default, its other handlers, or UserChoice.
	LSTATUS first_error = ERROR_SUCCESS;
	const auto record = [&](LSTATUS status)
	{
		if (status != ERROR_SUCCESS && !missing(status) && first_error == ERROR_SUCCESS)
			first_error = status;
	};
	for (const auto& rom : roms)
		record(RegDeleteKeyValueW(HKEY_CURRENT_USER,
			(std::wstring(classes) + rom.extension + L"\\OpenWithProgids").c_str(), rom.progid));
	record(RegDeleteKeyValueW(HKEY_CURRENT_USER, registered_apps, L"GoodBoy"));
	for (const auto& rom : roms)
		record(RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(classes) + rom.progid).c_str()));
	record(RegDeleteTreeW(HKEY_CURRENT_USER, capabilities));
	refresh_shell();
	if (first_error != ERROR_SUCCESS) return registry_error("Removal", first_error);
	return "GoodBoy registration removed. If it was your default, choose another app in Windows.";
}

std::string open_default_apps()
{
	const auto result = reinterpret_cast<INT_PTR>(
		ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL));
	if (result <= 32)
		return "Could not open Windows default apps. Use Open with in File Explorer instead.";
	return "Select GoodBoy for .gb and .gbc in Windows default apps.";
}
}
#endif
