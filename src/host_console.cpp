#include "host_console.h"

#if defined(_WIN32) && defined(GOODBOY_GUI_SUBSYSTEM)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>
#include <utility>

namespace host_console
{
namespace
{
	std::mutex console_mutex;
	std::atomic<bool> output_ready{false};
	std::atomic<bool> error_ready{false};
	std::vector<std::string> pending_errors;
	bool attached = false;
	bool owned = false;

	bool valid_handle(HANDLE handle)
	{
		return handle && handle != INVALID_HANDLE_VALUE &&
			GetFileType(handle) != FILE_TYPE_UNKNOWN;
	}

	HANDLE stream_handle(FILE* stream)
	{
		const int fd = _fileno(stream);
		if (fd < 0) return nullptr; // GUI CRT streams can have descriptor -2.
		const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
		return valid_handle(handle) ? handle : nullptr;
	}

	// Keep inherited redirect handles. Attaching a console can replace the
	// Win32 standard handles, and the CRT may not have a FILE binding yet.
	bool bind_inherited(FILE* stream, DWORD id)
	{
		if (const auto handle = stream_handle(stream))
		{
			SetStdHandle(id, handle);
			return true;
		}
		const auto inherited = GetStdHandle(id);
		if (!valid_handle(inherited)) return false;
		HANDLE copy = nullptr;
		if (!DuplicateHandle(GetCurrentProcess(), inherited, GetCurrentProcess(),
			&copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) return false;
		// freopen gives the unbound FILE its own valid CRT descriptor.
		if (!std::freopen("NUL", "w", stream))
		{
			CloseHandle(copy);
			return false;
		}
		const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(copy), _O_WRONLY | _O_TEXT);
		if (fd < 0)
		{
			CloseHandle(copy);
			return false;
		}
		const int target = _fileno(stream);
		const bool ok = _dup2(fd, target) == 0;
		_close(fd); // The target owns its duplicate on success.
		// Keep the temporary NUL stream open on failure; a later
		// console request can still reopen it. The ready flag stays false.
		if (!ok) return false;
		SetStdHandle(id, stream_handle(stream));
		std::clearerr(stream);
		if (id == STD_ERROR_HANDLE) std::setvbuf(stream, nullptr, _IONBF, 0);
		return true;
	}

	bool bind_console(FILE* stream, DWORD id)
	{
		if (!std::freopen("CONOUT$", "w", stream)) return false;
		SetStdHandle(id, stream_handle(stream));
		std::clearerr(stream);
		if (id == STD_ERROR_HANDLE) std::setvbuf(stream, nullptr, _IONBF, 0);
		return true;
	}

	void restore_handles()
	{
		if (output_ready) SetStdHandle(STD_OUTPUT_HANDLE, stream_handle(stdout));
		if (error_ready) SetStdHandle(STD_ERROR_HANDLE, stream_handle(stderr));
	}

	void request_locked(bool output, bool errors)
	{
		if ((!output || output_ready) && (!errors || error_ready)) return;
		if (!attached)
		{
			if (!AllocConsole()) return;
			attached = owned = true;
			SetConsoleTitleW(L"GoodBoy console");
			restore_handles();
		}
		// Do not rebind unrelated streams, especially existing pipes/files.
		if (output && !output_ready) output_ready = bind_console(stdout, STD_OUTPUT_HANDLE);
		if (errors && !error_ready) error_ready = bind_console(stderr, STD_ERROR_HANDLE);
	}

	void show_message(const char* message, unsigned flags)
	{
		const int count = MultiByteToWideChar(CP_UTF8, 0, message, -1, nullptr, 0);
		if (count > 0)
		{
			std::wstring wide(static_cast<size_t>(count), L'\0');
			if (MultiByteToWideChar(CP_UTF8, 0, message, -1, wide.data(), count))
			{
				MessageBoxW(nullptr, wide.c_str(), L"GoodBoy", MB_OK | flags);
				return;
			}
		}
		MessageBoxA(nullptr, message, "GoodBoy", MB_OK | flags);
	}
}

void initialize()
{
	std::lock_guard<std::mutex> lock(console_mutex);
	output_ready = bind_inherited(stdout, STD_OUTPUT_HANDLE);
	error_ready = bind_inherited(stderr, STD_ERROR_HANDLE);
	// An existing pipe or disk redirect takes precedence over attaching.
	// Never allocate a console merely because the application was launched.
	if (!output_ready || !error_ready)
	{
		attached = AttachConsole(ATTACH_PARENT_PROCESS) || GetLastError() == ERROR_ACCESS_DENIED;
		if (attached)
		{
			restore_handles();
			if (!output_ready) output_ready = bind_console(stdout, STD_OUTPUT_HANDLE);
			if (!error_ready) error_ready = bind_console(stderr, STD_ERROR_HANDLE);
		}
	}
}

void request_output(bool output, bool errors)
{
	std::lock_guard<std::mutex> lock(console_mutex);
	request_locked(output, errors);
}

bool stdout_available() { return output_ready.load(std::memory_order_acquire); }
bool stderr_available() { return error_ready.load(std::memory_order_acquire); }

std::string take_errors()
{
	std::vector<std::string> errors;
	{
		std::lock_guard<std::mutex> lock(console_mutex);
		errors.swap(pending_errors);
	}
	std::string message;
	for (const auto& error : errors)
	{
		if (!message.empty()) message += "\n\n";
		message += error;
	}
	return message;
}

void show_error_dialog(const char* message) { show_message(message, MB_ICONERROR); }

void error(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	if (stderr_available())
	{
		std::vfprintf(stderr, format, args);
		std::fflush(stderr);
	}
	else
	{
		// Format without opening a console or presenting a modal on the
		// emulation worker. An error may arrive during a link byte wait.
		va_list length_args;
		va_copy(length_args, args);
		const int length = std::vsnprintf(nullptr, 0, format, length_args);
		va_end(length_args);
		std::string message = "GoodBoy reported an error.";
		if (length > 0)
		{
			message.resize(static_cast<size_t>(length) + 1);
			std::vsnprintf(message.data(), message.size(), format, args);
			message.resize(static_cast<size_t>(length));
		}
		while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) message.pop_back();
		std::lock_guard<std::mutex> lock(console_mutex);
		if (std::find(pending_errors.begin(), pending_errors.end(), message) == pending_errors.end())
			pending_errors.push_back(std::move(message));
	}
	va_end(args);
}

void finish(bool failure, bool help)
{
	if (!owned || (!failure && !help)) return;
	// An explicitly opened console disappears when the process exits.
	// Keep short-lived help or startup-failure output readable.
	if (output_ready) std::fflush(stdout);
	if (error_ready) std::fflush(stderr);
	if (help)
		show_message("Command-line help is in the console. Click OK to close.", MB_ICONINFORMATION);
	else
		show_message("GoodBoy reported an error in the console. Click OK to close.", MB_ICONERROR);
}
}
#endif
