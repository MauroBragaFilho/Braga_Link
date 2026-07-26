#include <obs-module.h>
#include "bdsm-link-dock.hpp"

// Define the plugin module
OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("bdsm-link-obs", "en-US")
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Braga Digital Studio Mobile - Link Monitor Plugin";
}

// Global dock object
static BdsmLinkDock *dock = nullptr;

// Module initialization
bool obs_module_load(void)
{
	blog(LOG_INFO, "[BDSM-Link] Plugin loaded.");
	
    // We will initialize the Qt Dock here later.
    // For now, just register successful load.
	
	return true;
}

// Module cleanup
void obs_module_unload(void)
{
	blog(LOG_INFO, "[BDSM-Link] Plugin unloaded.");
}
