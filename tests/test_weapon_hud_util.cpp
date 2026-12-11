// Standalone unit tests for weapon_hud_util.h (no OBS / OpenCV linkage).
#include "../src/weapon_hud_util.h"

#include <cstdio>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                 \
	do {                                                                              \
		if (!(cond)) {                                                            \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			g_failures++;                                                     \
		}                                                                         \
	} while (0)

#define EXPECT_EQ(a, b)                                                                                     \
	do {                                                                                                \
		auto _av = (a);                                                                             \
		auto _bv = (b);                                                                             \
		if (!(_av == _bv)) {                                                                        \
			std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b);         \
			g_failures++;                                                                       \
		}                                                                                           \
	} while (0)

static void test_default_crop_spec()
{
	HudCropSpec s = crop_spec_from_roi(HudRoi{WHF_OCR_X1, WHF_OCR_Y1, WHF_OCR_X2, WHF_OCR_Y2});
	EXPECT_EQ(s.anchor_x, 1500);
	EXPECT_EQ(s.anchor_y, 954);
	EXPECT_EQ(s.width, 369);
	EXPECT_EQ(s.height, 103);
}

static void test_invalid_roi_falls_back()
{
	HudCropSpec s = crop_spec_from_roi(HudRoi{100, 100, 50, 200}); // inverted x
	EXPECT_EQ(s.anchor_x, 1500);
	EXPECT_EQ(s.width, 369);
	s = crop_spec_from_roi(HudRoi{-5, 0, 10, 10}); // negative
	EXPECT_EQ(s.height, 103);
	s = crop_spec_from_roi(HudRoi{0, 0, 0, 0}); // empty
	EXPECT_EQ(s.anchor_y, 954);
}

static void test_parse_roi_string()
{
	HudRoi r{};
	EXPECT_TRUE(parse_roi_string("1490,900,1870,1080", &r));
	EXPECT_EQ(r.x1, 1490);
	EXPECT_EQ(r.y2, 1080);
	EXPECT_TRUE(parse_roi_string(" 1 , 2 , 30 , 40 ", &r));
	EXPECT_EQ(r.x2, 30);
	EXPECT_TRUE(!parse_roi_string("", &r));
	EXPECT_TRUE(!parse_roi_string("1,2,3", &r));
	EXPECT_TRUE(!parse_roi_string("1,2,3,4,5", &r));
	EXPECT_TRUE(!parse_roi_string("a,b,c,d", &r));
	EXPECT_TRUE(!parse_roi_string("10,10,5,20", &r));
	EXPECT_TRUE(!parse_roi_string("1,2,3,", &r));
	EXPECT_TRUE(!parse_roi_string("-1,2,30,40", &r));
	// failure leaves the output untouched
	r = HudRoi{7, 7, 9, 9};
	EXPECT_TRUE(!parse_roi_string("bad", &r));
	EXPECT_EQ(r.x1, 7);
}

static void test_game_profiles()
{
	auto defaults = default_game_profiles();
	EXPECT_EQ(defaults.size(), (size_t)2);
	EXPECT_EQ(roi_for_game(defaults, "Apex Legends"), std::string("1490,900,1870,1080"));
	EXPECT_EQ(roi_for_game(defaults, "Valorant"), std::string());
	EXPECT_EQ(roi_for_game(defaults, "Nope"), std::string());

	std::vector<GameProfile> user = {{"Apex Legends", "1,2,3,4"}, {"CS2", "5,6,7,8"}, {"", "9,9,9,9"}};
	auto merged = merge_game_profiles(defaults, user);
	EXPECT_EQ(merged.size(), (size_t)3); // empty name skipped
	EXPECT_EQ(roi_for_game(merged, "Apex Legends"), std::string("1,2,3,4"));
	EXPECT_EQ(roi_for_game(merged, "CS2"), std::string("5,6,7,8"));
	EXPECT_EQ(roi_for_game(merged, "Valorant"), std::string());
}

int main()
{
	test_default_crop_spec();
	test_invalid_roi_falls_back();
	test_parse_roi_string();
	test_game_profiles();
	if (g_failures) {
		std::fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("weapon_hud_util tests passed\n");
	return 0;
}
