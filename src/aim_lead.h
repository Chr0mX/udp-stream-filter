#pragma once

// Weapon-aware projectile lead inputs. Pure logic, shared by every slot:
// ocr1 is wired first and ocr2 calls the exact same compute_aim_lead() with
// its own SlotState.
//
// Data comes from Axiom's weapon_profiles.json (see
// examples/weapon_profiles.json): per weapon a projectile speed and gravity
// (null = unknown, Axiom then uses its manual settings) and an optic -> zoom
// map. Names match ignoring case and punctuation.

#include "weapon_detect.h"

#include <string>
#include <vector>

struct AimLeadParams {
	bool speed_known = false;
	double projectile_speed_mps = 0.0;
	bool gravity_known = false;
	double gravity_mps2 = 0.0;
	double zoom = 1.0;  // from the detected optic; 1 when unknown
	std::string source; // "default" or "weapon:<id>" -- for diagnostics
};

struct WeaponLeadEntry {
	CatalogEntry id;
	bool speed_known = false;
	double projectile_speed_mps = 0.0;
	bool gravity_known = false;
	double gravity_mps2 = 0.0;
};

struct OpticEntry {
	CatalogEntry id;
	double zoom = 1.0;
};

struct AimLeadTable {
	AimLeadParams fallback; // used when the weapon is unknown or stale
	std::vector<WeaponLeadEntry> weapons;
	std::vector<OpticEntry> optics;
	// Detected for diagnostics/state only; weapon_profiles.json has no
	// attachment data, so they do not change the lead.
	std::vector<CatalogEntry> attachments;
};

inline DetectCatalogs catalogs_from_table(const AimLeadTable &t)
{
	DetectCatalogs c;
	for (const WeaponLeadEntry &w : t.weapons)
		c.weapons.push_back(w.id);
	for (const OpticEntry &o : t.optics)
		c.scopes.push_back(o.id);
	c.attachments = t.attachments;
	return c;
}

// Weapon -> speed/gravity (unknown stays unknown); optic -> zoom. An unknown
// or stale weapon returns the table's fallback, never garbage.
inline AimLeadParams compute_aim_lead(const AimLeadTable &t, const SlotState &st)
{
	AimLeadParams out = t.fallback;
	out.source = "default";
	if (!st.valid || st.weapon.empty())
		return out;
	const WeaponLeadEntry *w = nullptr;
	for (const WeaponLeadEntry &e : t.weapons)
		if (e.id.id == st.weapon) {
			w = &e;
			break;
		}
	if (!w)
		return out;

	out.speed_known = w->speed_known;
	out.projectile_speed_mps = w->projectile_speed_mps;
	out.gravity_known = w->gravity_known;
	out.gravity_mps2 = w->gravity_mps2;
	out.source = "weapon:" + st.weapon;
	if (!st.scope.empty())
		for (const OpticEntry &o : t.optics)
			if (o.id.id == st.scope) {
				out.zoom = o.zoom;
				break;
			}
	return out;
}
