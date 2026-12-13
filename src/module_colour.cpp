// module_colour.cpp -- OBS module entry points for the Colour plugin (one visible filter,
// "UDP Stream (Colour)" with a HUD / OCR section; plus the hidden legacy "UDP Hud (Colour)" id).
#include "udp_stream_filter.h"
#include "weapon_hud_filter.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("xudp", "en-US")

#ifdef _WIN32
static bool g_wsa_started = false;
#endif

bool obs_module_load(void)
{
#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
		g_wsa_started = true;
	} else {
		blog(LOG_ERROR, "[xudp] WSAStartup failed");
	}
#endif
	udp_stream_register();
	weapon_hud_register();
	return true;
}

void obs_module_unload(void)
{
#ifdef _WIN32
	if (g_wsa_started)
		WSACleanup();
#endif
}
