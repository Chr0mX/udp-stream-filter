#pragma once

// Pure helpers for the "UDP Stream (Weapon HUD)" filter. No OBS types, no
// sockets, no OpenCV, so tests link this with nothing but a C++ toolchain.

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

// Default OCR1 weapon-text crop, source pixels (1080p reference).
static const int WHF_OCR_X1 = 1500;
static const int WHF_OCR_Y1 = 954;
static const int WHF_OCR_X2 = 1869;
static const int WHF_OCR_Y2 = 1057;

struct HudRoi {
	int x1;
	int y1;
	int x2;
	int y2;
};

struct HudCropSpec {
	int anchor_x;
	int anchor_y;
	int width;
	int height;
};

// A box is usable when it is non-negative and has positive width and height.
inline bool roi_valid(const HudRoi &r)
{
	return r.x1 >= 0 && r.y1 >= 0 && r.x2 > r.x1 && r.y2 > r.y1;
}

// X1/Y1/X2/Y2 corners -> top-left anchor + size (what compute_capture_rect
// takes). An unusable box falls back to the default OCR crop, so a typo in
// the OBS fields can never produce a zero-size capture.
inline HudCropSpec crop_spec_from_roi(const HudRoi &r)
{
	HudRoi use = r;
	if (!roi_valid(use))
		use = HudRoi{WHF_OCR_X1, WHF_OCR_Y1, WHF_OCR_X2, WHF_OCR_Y2};
	return HudCropSpec{use.x1, use.y1, use.x2 - use.x1, use.y2 - use.y1};
}

// Parses "x1,y1,x2,y2" (the game.json format). Returns false for an empty
// string (a game with no ROI), the wrong field count, non-integers or an
// unusable box; `out` is only written on success.
inline bool parse_roi_string(const std::string &text, HudRoi *out)
{
	int vals[4] = {0, 0, 0, 0};
	int n = 0;
	size_t pos = 0;
	while (pos <= text.size()) {
		size_t comma = text.find(',', pos);
		std::string part = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
		size_t b = part.find_first_not_of(" \t");
		size_t e = part.find_last_not_of(" \t");
		if (b == std::string::npos)
			return false;
		part = part.substr(b, e - b + 1);
		if (n >= 4)
			return false;
		char *end = nullptr;
		long v = std::strtol(part.c_str(), &end, 10);
		if (end == part.c_str() || *end != '\0')
			return false;
		vals[n++] = (int)v;
		if (comma == std::string::npos)
			break;
		pos = comma + 1;
	}
	if (n != 4)
		return false;
	HudRoi r{vals[0], vals[1], vals[2], vals[3]};
	if (!roi_valid(r))
		return false;
	if (out)
		*out = r;
	return true;
}

struct GameProfile {
	std::string name;
	std::string roi; // "x1,y1,x2,y2"; may be empty (no ROI)
};

// Built-in list so the filter works on a PC without Axiom's game.json.
inline std::vector<GameProfile> default_game_profiles()
{
	return {GameProfile{"Apex Legends", "1490,900,1870,1080"}, GameProfile{"Valorant", ""}};
}

// Entries in `user` replace same-named defaults (case-sensitive) and new
// names are appended. Entries with an empty name are skipped.
inline std::vector<GameProfile> merge_game_profiles(std::vector<GameProfile> base,
						    const std::vector<GameProfile> &user)
{
	for (const GameProfile &u : user) {
		if (u.name.empty())
			continue;
		auto it = std::find_if(base.begin(), base.end(),
				       [&](const GameProfile &g) { return g.name == u.name; });
		if (it != base.end())
			it->roi = u.roi;
		else
			base.push_back(u);
	}
	return base;
}

// ROI string for a game name, or "" when the game is unknown or has none.
inline std::string roi_for_game(const std::vector<GameProfile> &games, const std::string &name)
{
	for (const GameProfile &g : games)
		if (g.name == name)
			return g.roi;
	return std::string();
}
