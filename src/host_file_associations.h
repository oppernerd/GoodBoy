#pragma once

#ifdef _WIN32
#include <string>

namespace host_file_associations
{
	// Explicit, current-user shell registration; never change UserChoice.
	// Each action returns a message for the Preferences UI.
	std::string register_roms();
	std::string unregister_roms();
	std::string open_default_apps();
}
#endif
