#pragma once

namespace f4sr::mf_page
{
	// Adds the F4SR page to F4SE Menu Framework (Nexus 105090) when its DLL is
	// loaded; does nothing otherwise. Call once all plugins are loaded.
	void Register();
}
