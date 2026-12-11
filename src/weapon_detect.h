#pragma once

// Weapon / scope / attachment detector for the Weapon HUD filter.
//
// Pure logic: no OBS types, no sockets, no OpenCV. It consumes text
// observations (what Axiom's OCR read from the ocr1 / ocr2 crops) and keeps a
// small, debounced state per slot. It never touches the frame loop; callers
// feed it from a listener thread and read snapshots from anywhere.
//
// Adding a weapon, scope or attachment is a data change (weapon_profiles.json), not a
// code change.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

enum class HudSlot { Ocr1 = 0, Ocr2 = 1 };

inline const char *slot_name(HudSlot s)
{
	return s == HudSlot::Ocr1 ? "ocr1" : "ocr2";
}

// One catalog row: canonical id plus alternative spellings the OCR may emit.
struct CatalogEntry {
	std::string id;
	std::vector<std::string> aliases;
};

struct DetectCatalogs {
	std::vector<CatalogEntry> weapons;
	std::vector<CatalogEntry> scopes;
	std::vector<CatalogEntry> attachments;
};

struct DetectConfig {
	double min_confidence = 0.60; // below this a text match is ignored
	int confirm_count = 2;        // same new weapon this many times in a row to switch
	int64_t stale_ms = 5000;      // no usable observation for this long -> state invalid
};

struct ParsedObservation {
	HudSlot slot = HudSlot::Ocr1;
	std::string weapon;
	std::string scope;
	std::vector<std::string> attachments;
};

struct SlotState {
	bool valid = false; // false = unknown (never seen, or stale): callers use their fallback
	std::string weapon; // canonical id, "" if unknown
	std::string scope;
	std::vector<std::string> attachments;
	double weapon_confidence = 0.0;
	double scope_confidence = 0.0;
	int64_t age_ms = -1; // ms since the last usable observation, -1 if never
};

// --- text helpers ---------------------------------------------------------

// Lowercase and keep letters/digits only: "R-301 Carbine" -> "r301carbine".
inline std::string normalize_key(const std::string &s)
{
	std::string out;
	for (unsigned char c : s)
		if (std::isalnum(c))
			out.push_back((char)std::tolower(c));
	return out;
}

inline std::string trim_copy(const std::string &s)
{
	size_t b = s.find_first_not_of(" \t\r\n");
	if (b == std::string::npos)
		return std::string();
	size_t e = s.find_last_not_of(" \t\r\n");
	return s.substr(b, e - b + 1);
}

inline int edit_distance(const std::string &a, const std::string &b)
{
	std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
	for (size_t j = 0; j <= b.size(); j++)
		prev[j] = (int)j;
	for (size_t i = 1; i <= a.size(); i++) {
		cur[0] = (int)i;
		for (size_t j = 1; j <= b.size(); j++) {
			int sub = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
			cur[j] = std::min(std::min(prev[j] + 1, cur[j - 1] + 1), sub);
		}
		std::swap(prev, cur);
	}
	return prev[b.size()];
}

// 1.0 = identical (after normalising), 0.0 = nothing in common.
inline double text_similarity(const std::string &a, const std::string &b)
{
	std::string na = normalize_key(a), nb = normalize_key(b);
	if (na.empty() || nb.empty())
		return 0.0;
	if (na == nb)
		return 1.0;
	size_t longest = std::max(na.size(), nb.size());
	return 1.0 - (double)edit_distance(na, nb) / (double)longest;
}

struct CatalogMatch {
	std::string id; // "" when nothing reached min_confidence
	double confidence = 0.0;
};

// Best catalog entry for `text`. Exact (normalised) id/alias hit = 1.0,
// otherwise the best fuzzy score. Below `min_conf` the id stays empty but
// the best score is still reported for diagnostics.
inline CatalogMatch match_catalog(const std::vector<CatalogEntry> &catalog, const std::string &text, double min_conf)
{
	CatalogMatch best;
	if (normalize_key(text).empty())
		return best;
	for (const CatalogEntry &e : catalog) {
		double s = text_similarity(e.id, text);
		for (const std::string &a : e.aliases)
			s = std::max(s, text_similarity(a, text));
		if (s > best.confidence) {
			best.confidence = s;
			best.id = e.id;
		}
	}
	if (best.confidence < min_conf)
		best.id.clear();
	return best;
}

// Observation line from Axiom (one per UDP datagram line):
//   ocr1: <weapon> | <scope> | <attachment>, <attachment>
// Slot is "ocr1" or "ocr2" (case-insensitive). Scope and attachments are
// optional; empty fields are fine ("ocr1: R-301 ||").
inline bool parse_observation_line(const std::string &line, ParsedObservation *out)
{
	size_t colon = line.find(':');
	if (colon == std::string::npos)
		return false;
	std::string slot = normalize_key(line.substr(0, colon));
	ParsedObservation obs;
	if (slot == "ocr1")
		obs.slot = HudSlot::Ocr1;
	else if (slot == "ocr2")
		obs.slot = HudSlot::Ocr2;
	else
		return false;

	std::string rest = line.substr(colon + 1);
	std::vector<std::string> fields;
	size_t pos = 0;
	while (true) {
		size_t bar = rest.find('|', pos);
		fields.push_back(trim_copy(rest.substr(pos, bar == std::string::npos ? std::string::npos : bar - pos)));
		if (bar == std::string::npos)
			break;
		pos = bar + 1;
	}
	obs.weapon = fields.size() > 0 ? fields[0] : std::string();
	obs.scope = fields.size() > 1 ? fields[1] : std::string();
	if (fields.size() > 2) {
		const std::string &atts = fields[2];
		size_t p = 0;
		while (p <= atts.size()) {
			size_t comma = atts.find(',', p);
			std::string a =
				trim_copy(atts.substr(p, comma == std::string::npos ? std::string::npos : comma - p));
			if (!a.empty())
				obs.attachments.push_back(a);
			if (comma == std::string::npos)
				break;
			p = comma + 1;
		}
	}
	if (obs.weapon.empty() && obs.scope.empty() && obs.attachments.empty())
		return false;
	if (out)
		*out = obs;
	return true;
}

// --- detector -------------------------------------------------------------

class WeaponDetector {
public:
	WeaponDetector() = default;

	void configure(const DetectCatalogs &catalogs, const DetectConfig &cfg)
	{
		std::lock_guard<std::mutex> lock(mtx_);
		catalogs_ = catalogs;
		cfg_ = cfg;
		if (cfg_.confirm_count < 1)
			cfg_.confirm_count = 1;
	}

	// Feeds one observation. Returns true when the slot's visible state
	// (weapon, scope or attachments) changed, so callers can log it.
	bool observe(const ParsedObservation &obs, int64_t now_ms)
	{
		std::lock_guard<std::mutex> lock(mtx_);
		Slot &s = slots_[(int)obs.slot];
		bool changed = false;
		bool usable = false;

		CatalogMatch w = match_catalog(catalogs_.weapons, obs.weapon, cfg_.min_confidence);
		if (!w.id.empty()) {
			usable = true;
			if (!s.st.valid || w.id == s.st.weapon) {
				// First sighting, or the same weapon again: take it.
				if (!s.st.valid || s.st.weapon != w.id)
					changed = true;
				s.st.weapon = w.id;
				s.st.weapon_confidence = w.confidence;
				s.candidate.clear();
				s.candidate_hits = 0;
			} else {
				// A different weapon must repeat before we switch, so one
				// misread frame cannot flip the aim lead.
				if (w.id == s.candidate)
					s.candidate_hits++;
				else {
					s.candidate = w.id;
					s.candidate_hits = 1;
				}
				if (s.candidate_hits >= cfg_.confirm_count) {
					s.st.weapon = w.id;
					s.st.weapon_confidence = w.confidence;
					s.candidate.clear();
					s.candidate_hits = 0;
					changed = true;
				}
			}
		}

		CatalogMatch sc = match_catalog(catalogs_.scopes, obs.scope, cfg_.min_confidence);
		if (!sc.id.empty()) {
			usable = true;
			if (sc.id != s.st.scope)
				changed = true;
			s.st.scope = sc.id;
			s.st.scope_confidence = sc.confidence;
		}

		if (!obs.attachments.empty()) {
			std::vector<std::string> found;
			for (const std::string &a : obs.attachments) {
				CatalogMatch m = match_catalog(catalogs_.attachments, a, cfg_.min_confidence);
				if (!m.id.empty() && std::find(found.begin(), found.end(), m.id) == found.end())
					found.push_back(m.id);
			}
			if (!found.empty()) {
				usable = true;
				std::sort(found.begin(), found.end());
				if (found != s.st.attachments)
					changed = true;
				s.st.attachments = found;
			}
		}

		if (usable) {
			if (!s.st.valid)
				changed = true;
			s.st.valid = true;
			s.last_ms = now_ms;
		}
		return changed;
	}

	// Snapshot with the stale fallback applied: after stale_ms without a
	// usable observation the state reads as invalid (unknown).
	SlotState state(HudSlot slot, int64_t now_ms) const
	{
		std::lock_guard<std::mutex> lock(mtx_);
		const Slot &s = slots_[(int)slot];
		SlotState out = s.st;
		if (!s.st.valid)
			return out;
		out.age_ms = now_ms - s.last_ms;
		if (out.age_ms > cfg_.stale_ms)
			out.valid = false;
		return out;
	}

private:
	struct Slot {
		SlotState st;
		int64_t last_ms = 0;
		std::string candidate;
		int candidate_hits = 0;
	};
	mutable std::mutex mtx_;
	DetectCatalogs catalogs_;
	DetectConfig cfg_;
	Slot slots_[2];
};
