#pragma once
#include "host_console.h"
#include <cstdio>
#include <string>

// The worker returns desktop file errors to the main thread. Callers
// without an error sink (including command-line startup) retain stderr.
inline void append_file_error(std::string& errors, const std::string& message)
{
	if (!errors.empty()) errors += "\n\n";
	errors += message;
}

inline void report_file_error(std::string* errors, const std::string& message)
{
	if (errors) append_file_error(*errors, message);
	else errorprintf("%s\n", message.c_str());
}
