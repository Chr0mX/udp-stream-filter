// Standalone unit tests for weapon_detect.h and aim_lead.h (no OBS / OpenCV).
#include "../src/aim_lead.h"

#include <cmath>
#include <cstdio>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                 \
	do {                                                                              \
		if (!(cond)) {                                                            \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			g_failures++;                                                     \
		}                                                                         \
	} while (0)

#define EXPECT_EQ(a, b)                                                                     \
	do {                                                                                \
		auto _av = (a);                                                             \
		auto _bv = (b);                                                             \
		if (!(_av == _bv)) {                                                        \
			std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
			g_failures++;                                                       \
		}                                                                           \
	} while (0)

#define EXPECT_NEAR(a, b)                                                                   \
	do {                                                                                \
		if (std::fabs((double)(a) - (double)(b)) > 1e-9) {                          \
			std::fprintf(stderr, "FAIL %s:%d: %s !~ %s\n", __FILE__, __LINE__, #a, #b); \
			g_failures++;                                                       \
		}                                                                           \
	} while (0)

static AimLeadTable make_table()
{
	AimLeadTable t;
	t.fallback.lead_scale = 1.0;
	t.fallback.offset_y = 0.0;
	t.weapons.push_back({{"R-301", {"r301", "r-301 carbine"}}, 1.0, 0.0});
	t.weapons.push_back({{"Flatline", {"vk-47 flatline"}}, 1.2, 2.0});
	t.scopes.push_back({{"2x", {"2x hcog"}}, 1.1, 0.0, 1.0});
	t.attachments.push_back({{"Extended Mag", {"ext mag"}}, 1.0, 0.05, 0.0});
	t.attachments.push_back({{"Stock", {}}, 1.0, 0.10, 0.5});
	return t;
}

static void test_parse_line()
{
	ParsedObservation o;
	EXPECT_TRUE(parse_observation_line("ocr1: R-301 | 2x HCOG | ext mag, stock", &o));
	EXPECT_TRUE(o.slot == HudSlot::Ocr1);
	EXPECT_EQ(o.weapon, std::string("R-301"));
	EXPECT_EQ(o.scope, std::string("2x HCOG"));
	EXPECT_EQ(o.attachments.size(), (size_t)2);
	EXPECT_TRUE(parse_observation_line("OCR2:Flatline", &o));
	EXPECT_TRUE(o.slot == HudSlot::Ocr2);
	EXPECT_TRUE(o.scope.empty());
	EXPECT_TRUE(!parse_observation_line("ocr3: R-301", &o));
	EXPECT_TRUE(!parse_observation_line("no colon here", &o));
	EXPECT_TRUE(!parse_observation_line("ocr1: ||", &o));
}

static void test_fuzzy_match()
{
	AimLeadTable t = make_table();
	DetectCatalogs c = catalogs_from_table(t);
	CatalogMatch m = match_catalog(c.weapons, "r-301", 0.6);
	EXPECT_EQ(m.id, std::string("R-301"));
	EXPECT_NEAR(m.confidence, 1.0);
	m = match_catalog(c.weapons, "Flatiine", 0.6); // OCR misread l -> i
	EXPECT_EQ(m.id, std::string("Flatline"));
	EXPECT_TRUE(m.confidence < 1.0 && m.confidence >= 0.6);
	m = match_catalog(c.weapons, "xyzzy", 0.6);
	EXPECT_TRUE(m.id.empty());
}

static void test_detector_confirm_and_stale()
{
	AimLeadTable t = make_table();
	WeaponDetector d;
	DetectConfig cfg;
	cfg.confirm_count = 2;
	cfg.stale_ms = 1000;
	d.configure(catalogs_from_table(t), cfg);

	ParsedObservation a;
	a.slot = HudSlot::Ocr1;
	a.weapon = "R-301";
	EXPECT_TRUE(d.observe(a, 0)); // first sighting changes state
	EXPECT_EQ(d.state(HudSlot::Ocr1, 10).weapon, std::string("R-301"));

	ParsedObservation b = a;
	b.weapon = "Flatline";
	EXPECT_TRUE(!d.observe(b, 100)); // one misread does not switch
	EXPECT_EQ(d.state(HudSlot::Ocr1, 100).weapon, std::string("R-301"));
	EXPECT_TRUE(d.observe(b, 200)); // second consecutive does
	EXPECT_EQ(d.state(HudSlot::Ocr1, 200).weapon, std::string("Flatline"));

	// A lone flicker back and forth never switches.
	EXPECT_TRUE(!d.observe(a, 300));
	EXPECT_TRUE(!d.observe(b, 400));
	EXPECT_EQ(d.state(HudSlot::Ocr1, 400).weapon, std::string("Flatline"));

	// Low-confidence junk is ignored (fallback = keep last good state).
	ParsedObservation junk = a;
	junk.weapon = "qqqqq";
	EXPECT_TRUE(!d.observe(junk, 500));
	EXPECT_EQ(d.state(HudSlot::Ocr1, 500).weapon, std::string("Flatline"));

	// Stale: after stale_ms with no usable observation the state is unknown.
	EXPECT_TRUE(d.state(HudSlot::Ocr1, 1200).valid);
	EXPECT_TRUE(!d.state(HudSlot::Ocr1, 2000).valid);

	// ocr2 is independent.
	EXPECT_TRUE(!d.state(HudSlot::Ocr2, 400).valid);
}

static void test_aim_lead()
{
	AimLeadTable t = make_table();

	SlotState unknown;
	AimLeadParams p = compute_aim_lead(t, unknown);
	EXPECT_EQ(p.source, std::string("default"));
	EXPECT_NEAR(p.lead_scale, 1.0);

	SlotState st;
	st.valid = true;
	st.weapon = "Flatline";
	p = compute_aim_lead(t, st);
	EXPECT_EQ(p.source, std::string("weapon:Flatline"));
	EXPECT_NEAR(p.lead_scale, 1.2);
	EXPECT_NEAR(p.offset_y, 2.0);

	st.scope = "2x";
	st.attachments = {"Extended Mag", "Stock"};
	p = compute_aim_lead(t, st);
	EXPECT_NEAR(p.lead_scale, 1.2 * 1.1 + 0.05 + 0.10);
	EXPECT_NEAR(p.offset_y, 2.0 + 1.0 + 0.0 + 0.5);

	// Weapon not in the table -> fallback, not garbage.
	st.weapon = "Mystery Gun";
	EXPECT_EQ(compute_aim_lead(t, st).source, std::string("default"));

	// ocr2 uses the very same function.
	WeaponDetector d;
	d.configure(catalogs_from_table(t), DetectConfig{});
	ParsedObservation o;
	o.slot = HudSlot::Ocr2;
	o.weapon = "R-301";
	d.observe(o, 0);
	EXPECT_EQ(compute_aim_lead(t, d.state(HudSlot::Ocr2, 1)).source, std::string("weapon:R-301"));
}

int main()
{
	test_parse_line();
	test_fuzzy_match();
	test_detector_confirm_and_stale();
	test_aim_lead();
	if (g_failures) {
		std::fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("weapon_detect tests passed\n");
	return 0;
}
