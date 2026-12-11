#pragma once

// Weapon-aware aim lead. Pure logic, shared by every slot: ocr1 is wired
// first, and ocr2 calls the exact same compute_aim_lead() with its own
// SlotState. Values come from weapons.json (see examples/weapons.json).

#include "weapon_detect.h"

#include <string>
#include <vector>

struct AimLeadParams {
	double lead_scale = 1.0; // multiplier on the target-velocity lead
	double offset_y = 0.0;   // vertical aim offset, source pixels
	std::string source;      // "default" or "weapon:<id>" -- for diagnostics
};

struct WeaponLeadEntry {
	CatalogEntry id;
	double lead_scale = 1.0;
	double offset_y = 0.0;
};

// Scopes scale the lead; attachments add to it. Both may shift the offset.
struct ModLeadEntry {
	CatalogEntry id;
	double scale_mul = 1.0; // scopes
	double scale_add = 0.0; // attachments
	double offset_y_add = 0.0;
};

struct AimLeadTable {
	AimLeadParams fallback; // used when the weapon is unknown or stale
	std::vector<WeaponLeadEntry> weapons;
	std::vector<ModLeadEntry> scopes;
	std::vector<ModLeadEntry> attachments;
};

inline DetectCatalogs catalogs_from_table(const AimLeadTable &t)
{
	DetectCatalogs c;
	for (const WeaponLeadEntry &w : t.weapons)
		c.weapons.push_back(w.id);
	for (const ModLeadEntry &m : t.scopes)
		c.scopes.push_back(m.id);
	for (const ModLeadEntry &m : t.attachments)
		c.attachments.push_back(m.id);
	return c;
}

inline const ModLeadEntry *find_mod(const std::vector<ModLeadEntry> &v, const std::string &id)
{
	for (const ModLeadEntry &m : v)
		if (m.id.id == id)
			return &m;
	return nullptr;
}

// weapon lead -> * scope scale_mul -> + attachment scale_add; offsets add.
// Unknown/stale weapon returns the table's fallback (never garbage).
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

	double scale = w->lead_scale;
	double offset = w->offset_y;
	if (!st.scope.empty())
		if (const ModLeadEntry *m = find_mod(t.scopes, st.scope)) {
			scale *= m->scale_mul;
			offset += m->offset_y_add;
		}
	for (const std::string &a : st.attachments)
		if (const ModLeadEntry *m = find_mod(t.attachments, a)) {
			scale += m->scale_add;
			offset += m->offset_y_add;
		}
	out.lead_scale = scale;
	out.offset_y = offset;
	out.source = "weapon:" + st.weapon;
	return out;
}
