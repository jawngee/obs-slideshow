/*
 * Ken Burns Slideshow for OBS Studio
 * Copyright (C) 2026 jawngee
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "image-probe.hpp"
#include "ken-burns-core.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace kb;

namespace {

int g_failures = 0;

void fail(const char *expression, const char *file, int line, const std::string &detail = {})
{
	++g_failures;
	std::cerr << file << ":" << line << ": check failed: " << expression;
	if (!detail.empty())
		std::cerr << " (" << detail << ")";
	std::cerr << "\n";
}

#define CHECK(...)                                                             \
	do {                                                                   \
		if (!(__VA_ARGS__))                                            \
			fail(#__VA_ARGS__, __FILE__, __LINE__);                \
	} while (0)

#define CHECK_NEAR(actual, expected, eps)                                                         \
	do {                                                                                      \
		const double a_ = (actual);                                                       \
		const double e_ = (expected);                                                     \
		if (!(std::fabs(a_ - e_) <= (eps)))                                               \
			fail(#actual " ~= " #expected, __FILE__, __LINE__,                        \
			     "got " + std::to_string(a_) + ", expected " + std::to_string(e_));   \
	} while (0)

constexpr double kEps = 1e-6;

bool in_unit_range(double value)
{
	return value >= -1e-6 && value <= 1.0 + 1e-6;
}

void check_view_inside_image(const View &view)
{
	if (view.size_u <= 1.0 + kEps) {
		CHECK(in_unit_range(view.center_u - view.size_u * 0.5));
		CHECK(in_unit_range(view.center_u + view.size_u * 0.5));
	} else {
		CHECK_NEAR(view.center_u, 0.5, kEps);
	}
	if (view.size_v <= 1.0 + kEps) {
		CHECK(in_unit_range(view.center_v - view.size_v * 0.5));
		CHECK(in_unit_range(view.center_v + view.size_v * 0.5));
	} else {
		CHECK_NEAR(view.center_v, 0.5, kEps);
	}
}

void write_bytes(const std::filesystem::path &path, const std::vector<uint8_t> &bytes)
{
	std::ofstream file(path, std::ios::binary);
	file.write(reinterpret_cast<const char *>(bytes.data()),
		   static_cast<std::streamsize>(bytes.size()));
}

void put_be16(std::vector<uint8_t> &out, uint16_t v)
{
	out.push_back(static_cast<uint8_t>(v >> 8));
	out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void put_be32(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>(v >> 24));
	out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
	out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void put_le16(std::vector<uint8_t> &out, uint16_t v)
{
	out.push_back(static_cast<uint8_t>(v & 0xFF));
	out.push_back(static_cast<uint8_t>(v >> 8));
}

void put_le24(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>(v & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
}

void put_le32(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>(v & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void put_str(std::vector<uint8_t> &out, const char *s)
{
	while (*s)
		out.push_back(static_cast<uint8_t>(*s++));
}

void test_rng_and_shuffle()
{
	Rng a(12345);
	Rng b(12345);
	for (int i = 0; i < 8; ++i)
		CHECK(a.next_u64() == b.next_u64());

	Rng r(42);
	for (int i = 0; i < 64; ++i)
		CHECK(r.next_below(7) < 7);
	CHECK(r.next_below(1) == 0);
	CHECK(r.next_below(0) == 0);

	Rng s(999);
	const std::vector<size_t> order = shuffled_indices(10, s);
	CHECK(order.size() == 10);
	std::vector<int> seen(10, 0);
	for (size_t index : order)
		CHECK(index < 10 && ++seen[index] == 1);
	CHECK(order != std::vector<size_t>({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));

	Rng s2(999);
	CHECK(shuffled_indices(10, s2) == order);
	CHECK(shuffled_indices(0, s).empty());
	CHECK(shuffled_indices(1, s) == std::vector<size_t>({0}));
}

void test_easing()
{
	CHECK_NEAR(cubic_ease_in_out(0.0), 0.0, kEps);
	CHECK_NEAR(cubic_ease_in_out(1.0), 1.0, kEps);
	CHECK_NEAR(cubic_ease_in_out(0.5), 0.5, kEps);
	CHECK_NEAR(cubic_ease_in_out(0.25), 0.0625, kEps);
	CHECK_NEAR(cubic_ease_in_out(0.75), 0.9375, kEps);
	CHECK_NEAR(cubic_ease_in_out(-3.0), 0.0, kEps);
	CHECK_NEAR(cubic_ease_in_out(4.0), 1.0, kEps);

	CHECK_NEAR(eased_transition_progress(Transition::Fade, 0.25), 0.25, kEps);
	CHECK_NEAR(eased_transition_progress(Transition::Swipe, 0.25), 0.0625, kEps);
	CHECK_NEAR(eased_transition_progress(Transition::Slide, 0.75), 0.9375, kEps);
	CHECK_NEAR(eased_transition_progress(Transition::SwipeOpposite, 0.25), 0.0625, kEps);
	CHECK_NEAR(eased_transition_progress(Transition::SlideOpposite, 0.75), 0.9375, kEps);
	CHECK_NEAR(eased_transition_progress(Transition::Cut, 0.5), 0.5, kEps);
}

void test_output_size_and_durations()
{
	CHECK(resolve_output_size({0, 0}, "Auto") == Dimensions{0, 0});
	CHECK(resolve_output_size({4000, 3000}, "auto") == Dimensions{4000, 3000});
	CHECK(resolve_output_size({4000, 3000}, "") == Dimensions{4000, 3000});
	CHECK(resolve_output_size({4000, 3000}, "nonsense") == Dimensions{4000, 3000});
	CHECK(resolve_output_size({4000, 3000}, "1920x1080") == Dimensions{1920, 1080});
	CHECK(resolve_output_size({0, 0}, "1920x1080") == Dimensions{1920, 1080});
	CHECK(resolve_output_size({4000, 3000}, "16:9") == Dimensions{5333, 3000});
	CHECK(resolve_output_size({4000, 3000}, "1:1") == Dimensions{4000, 4000});
	CHECK(resolve_output_size({3000, 4000}, "16:9") == Dimensions{7111, 4000});
	CHECK(resolve_output_size({0, 0}, "16:9") == Dimensions{0, 0});
	CHECK(resolve_output_size({4000, 3000}, "99999x99999") ==
	      Dimensions{kMaxOutputDimension, kMaxOutputDimension});
	CHECK(resolve_output_size({4000, 3000}, "0x1080") == Dimensions{4000, 3000});

	CHECK(Config{}.transition_speed_ms == 1000);

	Config cfg;
	cfg.transition = Transition::Fade;
	cfg.slide_time_ms = 8000;
	cfg.transition_speed_ms = 700;
	CHECK(uses_transition(cfg));
	CHECK_NEAR(slide_interval_seconds(cfg), 8.0, kEps);
	CHECK_NEAR(slide_duration_seconds(cfg), 8.7, kEps);
	CHECK_NEAR(transition_duration_seconds(cfg), 0.7, kEps);

	cfg.transition = Transition::SlideOpposite;
	CHECK(uses_transition(cfg));
	CHECK_NEAR(slide_duration_seconds(cfg), 8.7, kEps);
	cfg.transition = Transition::SwipeOpposite;
	CHECK(uses_transition(cfg));
	CHECK_NEAR(slide_duration_seconds(cfg), 8.7, kEps);
	cfg.transition = Transition::SlideAdaptive;
	CHECK(uses_transition(cfg));
	CHECK_NEAR(slide_duration_seconds(cfg), 8.7, kEps);
	cfg.transition = Transition::SwipeAdaptive;
	CHECK(uses_transition(cfg));
	CHECK_NEAR(slide_duration_seconds(cfg), 8.7, kEps);

	cfg.transition = Transition::Cut;
	CHECK(!uses_transition(cfg));
	CHECK_NEAR(slide_interval_seconds(cfg), 8.0, kEps);
	CHECK_NEAR(slide_duration_seconds(cfg), 8.0, kEps);
	CHECK_NEAR(transition_duration_seconds(cfg), 0.0, kEps);

	cfg.transition = Transition::Swipe;
	cfg.transition_speed_ms = 0;
	CHECK(!uses_transition(cfg));
	CHECK_NEAR(slide_interval_seconds(cfg), 8.0, kEps);
	CHECK_NEAR(slide_duration_seconds(cfg), 8.0, kEps);

	cfg.slide_time_ms = 10;
	cfg.transition_speed_ms = 300;
	CHECK_NEAR(slide_interval_seconds(cfg), 0.1, kEps); /* 100ms minimum */
	CHECK_NEAR(slide_duration_seconds(cfg), 0.4, kEps);  /* + 300ms transition */
	cfg.transition = Transition::Cut;
	CHECK_NEAR(slide_interval_seconds(cfg), 0.05, kEps);
	CHECK_NEAR(slide_duration_seconds(cfg), 0.05, kEps);
	cfg.transition_speed_ms = -500;
	cfg.slide_time_ms = 99999999;
	cfg.transition = Transition::Fade;
	CHECK(uses_transition(cfg) == false);
	CHECK_NEAR(slide_interval_seconds(cfg), static_cast<double>(kMaxSlideTimeMs) / 1000.0, kEps);
	CHECK_NEAR(slide_duration_seconds(cfg), static_cast<double>(kMaxSlideTimeMs) / 1000.0, kEps);

	const std::vector<Dimensions> sizes{{100, 200}, {400, 300}, {1920, 50}, {0, 0}};
	CHECK(max_dimensions(sizes) == Dimensions{1920, 300});
	CHECK(max_dimensions({}) == Dimensions{0, 0});
}

void test_base_views()
{
	const Dimensions out{1920, 1080};
	View v = base_view({1920, 1080}, out, ScaleMode::Fill);
	CHECK_NEAR(v.size_u, 1.0, kEps);
	CHECK_NEAR(v.size_v, 1.0, kEps);
	CHECK_NEAR(v.center_u, 0.5, kEps);

	v = base_view({1080, 1080}, out, ScaleMode::Fill); /* tall square: crop top/bottom */
	CHECK_NEAR(v.size_u, 1.0, kEps);
	CHECK_NEAR(v.size_v, 0.5625, kEps);

	v = base_view({3840, 1080}, out, ScaleMode::Fit); /* panorama fits width, bars top/bottom */
	CHECK_NEAR(v.size_u, 1.0, kEps);
	CHECK_NEAR(v.size_v, 2.0, kEps);

	v = base_view({1080, 1920}, out, ScaleMode::Fit); /* portrait fits height */
	CHECK_NEAR(v.size_u, (1920.0 / 1080.0) / (1080.0 / 1920.0), kEps);
	CHECK_NEAR(v.size_v, 1.0, kEps);

	v = base_view({0, 0}, out, ScaleMode::Fill);
	CHECK_NEAR(v.size_u, 1.0, kEps);
	CHECK_NEAR(v.size_v, 1.0, kEps);
}

void test_zoom_motion()
{
	const Dimensions image{1920, 1080};
	const Dimensions out{1920, 1080};
	Rng rng(7);

	MotionPlan in = make_motion_plan(Motion::ZoomIn, 120.0, image, out, ScaleMode::Fill, true, rng);
	CHECK(in.active);
	CHECK(in.kind == MotionKind::ZoomIn);
	CHECK_NEAR(in.start.zoom, 1.0, kEps);
	CHECK_NEAR(in.end.zoom, 1.2, kEps);
	CHECK_NEAR(in.end.u, 0.5, kEps);
	CHECK_NEAR(in.end.v, 0.5, kEps);

	View start = evaluate_motion(in, 0.0, image, out, ScaleMode::Fill);
	View mid = evaluate_motion(in, 0.25, image, out, ScaleMode::Fill);
	View mid_linear = evaluate_motion(in, 0.5, image, out, ScaleMode::Fill);
	View end = evaluate_motion(in, 1.0, image, out, ScaleMode::Fill);
	CHECK_NEAR(start.size_u, 1.0, kEps);
	CHECK_NEAR(end.size_u, 1.0 / 1.2, kEps);
	CHECK_NEAR(end.size_v, 1.0 / 1.2, kEps);
	/* With cubic easing, 25% of time equals 6.25% of the move. */
	CHECK_NEAR(mid.size_u, 1.0 / (1.0 + 0.2 * 0.0625), kEps);
	CHECK_NEAR(mid_linear.size_u, 1.0 / 1.1, kEps);
	CHECK(start.size_u >= mid.size_u && mid.size_u >= end.size_u);

	MotionPlan out_plan =
		make_motion_plan(Motion::ZoomOut, 150.0, image, out, ScaleMode::Fill, true, rng);
	CHECK(out_plan.kind == MotionKind::ZoomOut);
	CHECK_NEAR(out_plan.start.zoom, 1.5, kEps);
	CHECK_NEAR(out_plan.end.zoom, 1.0, kEps);
	start = evaluate_motion(out_plan, 0.0, image, out, ScaleMode::Fill);
	end = evaluate_motion(out_plan, 1.0, image, out, ScaleMode::Fill);
	CHECK(start.size_u < end.size_u);

	/* Zoom amount is clamped to the supported range. */
	MotionPlan clamped =
		make_motion_plan(Motion::ZoomIn, 999.0, image, out, ScaleMode::Fill, false, rng);
	CHECK_NEAR(clamped.max_zoom, 3.0, kEps);
	clamped = make_motion_plan(Motion::ZoomIn, 10.0, image, out, ScaleMode::Fill, false, rng);
	CHECK_NEAR(clamped.max_zoom, 1.0, kEps);
	CHECK(!clamped.active);

	/* Easing disabled yields straight interpolation. */
	MotionPlan linear =
		make_motion_plan(Motion::ZoomIn, 200.0, image, out, ScaleMode::Fill, false, rng);
	View quarter = evaluate_motion(linear, 0.25, image, out, ScaleMode::Fill);
	CHECK_NEAR(quarter.size_u, 1.0 / 1.25, kEps);
}

void test_zoom_random_direction_motion()
{
	const Dimensions image{1600, 900};
	const Dimensions out{1600, 900};
	Rng rng(2027);
	int zoom_in_count = 0;
	int zoom_out_count = 0;
	for (int i = 0; i < 200; ++i) {
		MotionKind kind = MotionKind::PanLeftToRight;
		MotionPlan plan = make_motion_plan(Motion::ZoomRandomDirection, 150.0, image, out,
						   ScaleMode::Fill, false, rng, &kind);
		CHECK(plan.kind == kind);
		CHECK(plan.active);
		if (kind == MotionKind::ZoomIn) {
			++zoom_in_count;
			CHECK_NEAR(plan.start.zoom, 1.0, kEps);
			CHECK_NEAR(plan.end.zoom, 1.5, kEps);
			CHECK_NEAR(plan.start.u, 0.5, kEps);
			CHECK_NEAR(plan.end.u, 0.5, kEps);
			CHECK_NEAR(plan.start.v, 0.5, kEps);
			CHECK_NEAR(plan.end.v, 0.5, kEps);
		} else if (kind == MotionKind::ZoomOut) {
			++zoom_out_count;
			CHECK_NEAR(plan.start.zoom, 1.5, kEps);
			CHECK_NEAR(plan.end.zoom, 1.0, kEps);
			CHECK_NEAR(plan.start.u, 0.5, kEps);
			CHECK_NEAR(plan.end.u, 0.5, kEps);
			CHECK_NEAR(plan.start.v, 0.5, kEps);
			CHECK_NEAR(plan.end.v, 0.5, kEps);
		} else {
			CHECK(false);
		}
	}
	CHECK(zoom_in_count > 0);
	CHECK(zoom_out_count > 0);

	/* Same seed reproduces the same sequence of choices. */
	Rng first(99);
	Rng second(99);
	for (int i = 0; i < 20; ++i) {
		MotionKind first_kind = MotionKind::PanLeftToRight;
		MotionKind second_kind = MotionKind::PanLeftToRight;
		MotionPlan first_plan = make_motion_plan(Motion::ZoomRandomDirection, 120.0, image,
							 out, ScaleMode::Fill, true, first,
							 &first_kind);
		MotionPlan second_plan = make_motion_plan(Motion::ZoomRandomDirection, 120.0, image,
							  out, ScaleMode::Fill, true, second,
							  &second_kind);
		CHECK(first_kind == second_kind);
		CHECK(first_plan.kind == second_plan.kind);
		CHECK_NEAR(first_plan.start.zoom, second_plan.start.zoom, kEps);
		CHECK_NEAR(first_plan.end.zoom, second_plan.end.zoom, kEps);
	}
}

void test_zoom_alternating_direction_motion()
{
	const Dimensions image{1600, 900};
	const Dimensions out{1600, 900};
	Rng rng(17);

	MotionKind kind = MotionKind::PanLeftToRight;
	MotionPlan zoom_in = make_motion_plan(Motion::ZoomAlternatingDirection, 150.0, image, out,
					      ScaleMode::Fill, false, rng, &kind, false);
	CHECK(kind == MotionKind::ZoomIn);
	CHECK(zoom_in.kind == MotionKind::ZoomIn);
	CHECK(zoom_in.active);
	CHECK_NEAR(zoom_in.start.zoom, 1.0, kEps);
	CHECK_NEAR(zoom_in.end.zoom, 1.5, kEps);
	CHECK_NEAR(zoom_in.start.u, 0.5, kEps);
	CHECK_NEAR(zoom_in.end.u, 0.5, kEps);
	CHECK_NEAR(zoom_in.start.v, 0.5, kEps);
	CHECK_NEAR(zoom_in.end.v, 0.5, kEps);

	kind = MotionKind::PanLeftToRight;
	MotionPlan zoom_out = make_motion_plan(Motion::ZoomAlternatingDirection, 150.0, image,
					       out, ScaleMode::Fill, false, rng, &kind, true);
	CHECK(kind == MotionKind::ZoomOut);
	CHECK(zoom_out.kind == MotionKind::ZoomOut);
	CHECK(zoom_out.active);
	CHECK_NEAR(zoom_out.start.zoom, 1.5, kEps);
	CHECK_NEAR(zoom_out.end.zoom, 1.0, kEps);
	CHECK_NEAR(zoom_out.start.u, 0.5, kEps);
	CHECK_NEAR(zoom_out.end.u, 0.5, kEps);
	CHECK_NEAR(zoom_out.start.v, 0.5, kEps);
	CHECK_NEAR(zoom_out.end.v, 0.5, kEps);
}

void test_pan_motion()
{
	const Dimensions image{1920, 1080};
	const Dimensions out{1920, 1080};
	Rng rng(3);
	const double view = 1.0 / 1.2;
	const double half = view * 0.5;
	const double u_lo = half;
	const double u_hi = 1.0 - half;
	const double v_lo = half;
	const double v_hi = 1.0 - half;

	MotionPlan lr =
		make_motion_plan(Motion::PanLeftToRight, 120.0, image, out, ScaleMode::Fill, false, rng);
	CHECK(lr.kind == MotionKind::PanLeftToRight);
	CHECK(lr.active);
	View start = evaluate_motion(lr, 0.0, image, out, ScaleMode::Fill);
	View mid = evaluate_motion(lr, 0.5, image, out, ScaleMode::Fill);
	View end = evaluate_motion(lr, 1.0, image, out, ScaleMode::Fill);
	CHECK_NEAR(start.center_u, half, kEps);
	CHECK_NEAR(start.center_v, 0.5, kEps);
	CHECK_NEAR(mid.center_u, 0.5, kEps);
	CHECK_NEAR(end.center_u, 1.0 - half, kEps);
	CHECK_NEAR(start.size_u, view, kEps);
	CHECK_NEAR(end.size_u, view, kEps);
	CHECK_NEAR(start.center_v, end.center_v, kEps);

	MotionPlan rl =
		make_motion_plan(Motion::PanRightToLeft, 120.0, image, out, ScaleMode::Fill, false, rng);
	start = evaluate_motion(rl, 0.0, image, out, ScaleMode::Fill);
	end = evaluate_motion(rl, 1.0, image, out, ScaleMode::Fill);
	CHECK_NEAR(start.center_u, 1.0 - half, kEps);
	CHECK_NEAR(end.center_u, half, kEps);

	MotionPlan tb =
		make_motion_plan(Motion::PanTopToBottom, 120.0, image, out, ScaleMode::Fill, false, rng);
	start = evaluate_motion(tb, 0.0, image, out, ScaleMode::Fill);
	end = evaluate_motion(tb, 1.0, image, out, ScaleMode::Fill);
	CHECK_NEAR(start.center_v, half, kEps);
	CHECK_NEAR(end.center_v, 1.0 - half, kEps);
	CHECK_NEAR(start.center_u, 0.5, kEps);

	MotionPlan bt =
		make_motion_plan(Motion::PanBottomToTop, 120.0, image, out, ScaleMode::Fill, false, rng);
	start = evaluate_motion(bt, 0.0, image, out, ScaleMode::Fill);
	end = evaluate_motion(bt, 1.0, image, out, ScaleMode::Fill);
	CHECK_NEAR(start.center_v, 1.0 - half, kEps);
	CHECK_NEAR(end.center_v, half, kEps);

	/* Random and alternating pan directions. */
	Rng dir_rng(303);
	int lr_count = 0;
	int rl_count = 0;
	for (int i = 0; i < 200; ++i) {
		MotionKind kind = MotionKind::ZoomIn;
		MotionPlan plan = make_motion_plan(Motion::PanHorizontalRandomDirection, 120.0,
						   image, out, ScaleMode::Fill, false, dir_rng, &kind);
		CHECK(plan.kind == kind);
		if (kind == MotionKind::PanLeftToRight) {
			++lr_count;
			CHECK_NEAR(plan.start.u, u_lo, kEps);
			CHECK_NEAR(plan.end.u, u_hi, kEps);
		} else if (kind == MotionKind::PanRightToLeft) {
			++rl_count;
			CHECK_NEAR(plan.start.u, u_hi, kEps);
			CHECK_NEAR(plan.end.u, u_lo, kEps);
		} else {
			CHECK(false);
		}
		CHECK_NEAR(plan.start.v, 0.5, kEps);
		CHECK_NEAR(plan.end.v, 0.5, kEps);
	}
	CHECK(lr_count > 0 && rl_count > 0);

	MotionKind kind = MotionKind::ZoomIn;
	MotionPlan horizontal_alt = make_motion_plan(Motion::PanHorizontalAlternatingDirection,
						     120.0, image, out, ScaleMode::Fill, false,
						     dir_rng, &kind, false);
	CHECK(kind == MotionKind::PanLeftToRight);
	CHECK_NEAR(horizontal_alt.start.u, u_lo, kEps);
	CHECK_NEAR(horizontal_alt.end.u, u_hi, kEps);
	CHECK_NEAR(horizontal_alt.start.v, 0.5, kEps);

	kind = MotionKind::ZoomIn;
	horizontal_alt = make_motion_plan(Motion::PanHorizontalAlternatingDirection, 120.0, image,
					  out, ScaleMode::Fill, false, dir_rng, &kind, true);
	CHECK(kind == MotionKind::PanRightToLeft);
	CHECK_NEAR(horizontal_alt.start.u, u_hi, kEps);
	CHECK_NEAR(horizontal_alt.end.u, u_lo, kEps);
	CHECK_NEAR(horizontal_alt.start.v, 0.5, kEps);

	int tb_count = 0;
	int bt_count = 0;
	for (int i = 0; i < 200; ++i) {
		MotionKind vertical_kind = MotionKind::ZoomIn;
		MotionPlan plan = make_motion_plan(Motion::PanVerticalRandomDirection, 120.0, image,
						   out, ScaleMode::Fill, false, dir_rng,
						   &vertical_kind);
		CHECK(plan.kind == vertical_kind);
		if (vertical_kind == MotionKind::PanTopToBottom) {
			++tb_count;
			CHECK_NEAR(plan.start.v, v_lo, kEps);
			CHECK_NEAR(plan.end.v, v_hi, kEps);
		} else if (vertical_kind == MotionKind::PanBottomToTop) {
			++bt_count;
			CHECK_NEAR(plan.start.v, v_hi, kEps);
			CHECK_NEAR(plan.end.v, v_lo, kEps);
		} else {
			CHECK(false);
		}
		CHECK_NEAR(plan.start.u, 0.5, kEps);
		CHECK_NEAR(plan.end.u, 0.5, kEps);
	}
	CHECK(tb_count > 0 && bt_count > 0);

	kind = MotionKind::ZoomIn;
	MotionPlan vertical_alt = make_motion_plan(Motion::PanVerticalAlternatingDirection, 120.0,
						   image, out, ScaleMode::Fill, false, dir_rng,
						   &kind, false);
	CHECK(kind == MotionKind::PanTopToBottom);
	CHECK_NEAR(vertical_alt.start.v, v_lo, kEps);
	CHECK_NEAR(vertical_alt.end.v, v_hi, kEps);
	CHECK_NEAR(vertical_alt.start.u, 0.5, kEps);

	kind = MotionKind::ZoomIn;
	vertical_alt = make_motion_plan(Motion::PanVerticalAlternatingDirection, 120.0, image,
					out, ScaleMode::Fill, false, dir_rng, &kind, true);
	CHECK(kind == MotionKind::PanBottomToTop);
	CHECK_NEAR(vertical_alt.start.v, v_hi, kEps);
	CHECK_NEAR(vertical_alt.end.v, v_lo, kEps);
	CHECK_NEAR(vertical_alt.start.u, 0.5, kEps);

	/* Panning needs zoom headroom; at 100% there is nothing to pan across. */
	MotionPlan no_zoom =
		make_motion_plan(Motion::PanLeftToRight, 100.0, image, out, ScaleMode::Fill, false, rng);
	CHECK(!no_zoom.active);

	/* A wide image in Fill mode crops horizontally, so it can pan left/right at 100% zoom. */
	const Dimensions wide{3840, 1080};
	MotionPlan wide_lr =
		make_motion_plan(Motion::PanLeftToRight, 100.0, wide, out, ScaleMode::Fill, false, rng);
	CHECK(wide_lr.active);
	start = evaluate_motion(wide_lr, 0.0, wide, out, ScaleMode::Fill);
	end = evaluate_motion(wide_lr, 1.0, wide, out, ScaleMode::Fill);
	CHECK(end.center_u > start.center_u);
	CHECK_NEAR(start.size_u, 0.5, kEps);
	CHECK_NEAR(start.size_v, 1.0, kEps);
	MotionPlan wide_tb =
		make_motion_plan(Motion::PanTopToBottom, 100.0, wide, out, ScaleMode::Fill, false, rng);
	CHECK(!wide_tb.active);
}

void test_random_motion_and_bounds()
{
	const Dimensions images[] = {{1920, 1080}, {1080, 1920}, {1000, 1000}, {4000, 1000}, {800, 2400}};
	const Dimensions outputs[] = {{1920, 1080}, {1080, 1920}, {1000, 1000}};
	bool seen_zoom_in = false;
	bool seen_zoom_out = false;
	bool seen_lr = false;
	bool seen_rl = false;
	bool seen_tb = false;
	bool seen_bt = false;

	for (ScaleMode scale : {ScaleMode::Fill, ScaleMode::Fit}) {
		for (const Dimensions &image : images) {
			for (const Dimensions &out : outputs) {
				for (uint64_t seed = 1; seed <= 30; ++seed) {
					Rng a(seed);
					Rng b(seed);
					MotionKind kind_a = MotionKind::ZoomIn;
					MotionKind kind_b = MotionKind::ZoomIn;
					MotionPlan plan = make_motion_plan(Motion::Random, 120.0, image, out,
									   scale, true, a, &kind_a);
					MotionPlan plan_again = make_motion_plan(Motion::Random, 120.0, image,
										 out, scale, true, b, &kind_b);
					CHECK(kind_a == kind_b);
					CHECK(plan.kind == kind_a);
					CHECK(plan_again.kind == kind_a);
					CHECK_NEAR(plan.start.u, plan_again.start.u, kEps);
					CHECK_NEAR(plan.start.v, plan_again.start.v, kEps);
					CHECK_NEAR(plan.start.zoom, plan_again.start.zoom, kEps);
					CHECK_NEAR(plan.end.u, plan_again.end.u, kEps);
					CHECK_NEAR(plan.end.v, plan_again.end.v, kEps);
					CHECK_NEAR(plan.end.zoom, plan_again.end.zoom, kEps);

					switch (kind_a) {
					case MotionKind::ZoomIn:
						seen_zoom_in = true;
						break;
					case MotionKind::ZoomOut:
						seen_zoom_out = true;
						break;
					case MotionKind::PanLeftToRight:
						seen_lr = true;
						break;
					case MotionKind::PanRightToLeft:
						seen_rl = true;
						break;
					case MotionKind::PanTopToBottom:
						seen_tb = true;
						break;
					case MotionKind::PanBottomToTop:
						seen_bt = true;
						break;
					}

					for (int step = 0; step <= 20; ++step) {
						const double progress = step / 20.0;
						const View view = evaluate_motion(plan, progress, image, out, scale);
						CHECK(view.size_u > 0.0 && view.size_v > 0.0);
						check_view_inside_image(view);
						/* Never sample more zoomed-out than the base view. */
						const View base = base_view(image, out, scale);
						CHECK(view.size_u <= base.size_u + kEps);
						CHECK(view.size_v <= base.size_v + kEps);
						/* Never zoom in past the configured maximum. */
						CHECK(view.size_u >= base.size_u / plan.max_zoom - kEps);
						CHECK(view.size_v >= base.size_v / plan.max_zoom - kEps);
					}
				}
			}
		}
	}

	CHECK(seen_zoom_in && seen_zoom_out);
	CHECK(seen_lr && seen_rl && seen_tb && seen_bt);

	/* Fit mode: a square photo in a 16:9 canvas cannot crop horizontally at 120%. */
	Rng rng(5);
	const Dimensions square{1000, 1000};
	const Dimensions wide{1920, 1080};
	MotionPlan fit_pan =
		make_motion_plan(Motion::PanTopToBottom, 120.0, square, wide, ScaleMode::Fit, false, rng);
	CHECK_NEAR(base_view(square, wide, ScaleMode::Fit).size_u, 16.0 / 9.0, kEps);
	for (int step = 0; step <= 10; ++step) {
		View view = evaluate_motion(fit_pan, step / 10.0, square, wide, ScaleMode::Fit);
		CHECK_NEAR(view.center_u, 0.5, kEps);
		CHECK(view.size_u > 1.0);
		CHECK_NEAR(view.size_v, 1.0 / 1.2, kEps);
	}

	/* Invalid inputs yield a benign static plan. */
	MotionKind fallback = MotionKind::PanLeftToRight;
	MotionPlan invalid = make_motion_plan(Motion::Random, 120.0, {0, 0}, wide, ScaleMode::Fill, true,
					      rng, &fallback);
	CHECK(fallback == MotionKind::ZoomIn);
	CHECK(!invalid.active);
	const View invalid_view = evaluate_motion(invalid, 0.5, {0, 0}, wide, ScaleMode::Fill);
	CHECK_NEAR(invalid_view.size_u, 1.0, kEps);
}

void test_static_view_and_ids()
{
	Rng rng(1);
	const View base = base_view({1080, 1920}, {1920, 1080}, ScaleMode::Fill);
	const View still = static_view({1080, 1920}, {1920, 1080}, ScaleMode::Fill);
	CHECK_NEAR(still.center_u, 0.5, kEps);
	CHECK_NEAR(still.center_v, 0.5, kEps);
	CHECK_NEAR(still.size_u, base.size_u, kEps);
	CHECK_NEAR(still.size_v, base.size_v, kEps);

	for (Transition t : {Transition::Cut, Transition::Fade, Transition::Swipe, Transition::Slide,
			     Transition::SlideOpposite, Transition::SwipeOpposite,
			     Transition::SlideAdaptive, Transition::SwipeAdaptive}) {
		CHECK(transition_from_id(transition_id(t)) == t);
	}
	CHECK(transition_from_id("SWIPE") == Transition::Swipe);
	CHECK(transition_from_id("slide_opposite") == Transition::SlideOpposite);
	CHECK(transition_from_id("SWIPE_OPPOSITE") == Transition::SwipeOpposite);
	CHECK(transition_from_id("SLIDE_ADAPTIVE") == Transition::SlideAdaptive);
	CHECK(transition_from_id("swipe_adaptive") == Transition::SwipeAdaptive);
	CHECK(transition_from_id("bogus") == Transition::Fade);

	for (Motion m : {Motion::Random, Motion::ZoomIn, Motion::ZoomOut,
			 Motion::ZoomRandomDirection, Motion::ZoomAlternatingDirection,
			 Motion::PanLeftToRight, Motion::PanRightToLeft,
			 Motion::PanHorizontalRandomDirection,
			 Motion::PanHorizontalAlternatingDirection, Motion::PanTopToBottom,
			 Motion::PanBottomToTop, Motion::PanVerticalRandomDirection,
			 Motion::PanVerticalAlternatingDirection}) {
		CHECK(motion_from_id(motion_id(m)) == m);
	}
	CHECK(motion_from_id("PAN_LEFT_TO_RIGHT") == Motion::PanLeftToRight);
	CHECK(motion_from_id("zoom_in_or_out") == Motion::ZoomRandomDirection);
	CHECK(motion_from_id("zoom_in_then_out") == Motion::ZoomAlternatingDirection);
	CHECK(motion_from_id("bogus") == Motion::Random);

	CHECK(scale_mode_from_id(scale_mode_id(ScaleMode::Fill)) == ScaleMode::Fill);
	CHECK(scale_mode_from_id(scale_mode_id(ScaleMode::Fit)) == ScaleMode::Fit);
	CHECK(scale_mode_from_id("FIT") == ScaleMode::Fit);
	CHECK(scale_mode_from_id("bogus") == ScaleMode::Fill);

	for (PlaybackBehavior b : {PlaybackBehavior::AlwaysPlay, PlaybackBehavior::StopRestart,
				   PlaybackBehavior::PauseUnpause}) {
		CHECK(behavior_from_id(behavior_id(b)) == b);
	}
	CHECK(behavior_from_id("pause_unpause") == PlaybackBehavior::PauseUnpause);
	CHECK(behavior_from_id("bogus") == PlaybackBehavior::AlwaysPlay);

	for (SlideMode m : {SlideMode::Auto, SlideMode::Manual}) {
		CHECK(slide_mode_from_id(slide_mode_id(m)) == m);
	}
	CHECK(slide_mode_from_id("mode_manual") == SlideMode::Manual);
	CHECK(slide_mode_from_id("bogus") == SlideMode::Auto);
}

void test_transition_direction()
{
	const MotionKind motions[] = {MotionKind::ZoomIn,          MotionKind::ZoomOut,
				      MotionKind::PanLeftToRight, MotionKind::PanRightToLeft,
				      MotionKind::PanTopToBottom, MotionKind::PanBottomToTop};

	for (Transition t : {Transition::Cut, Transition::Fade, Transition::Swipe,
			     Transition::Slide}) {
		for (MotionKind m : motions)
			CHECK(transition_direction(t, m) == Direction::Left);
	}

	for (Transition t : {Transition::SlideOpposite, Transition::SwipeOpposite,
			     Transition::SlideAdaptive, Transition::SwipeAdaptive}) {
		CHECK(transition_direction(t, MotionKind::ZoomIn) == Direction::Left);
		CHECK(transition_direction(t, MotionKind::ZoomOut) == Direction::Left);
		CHECK(transition_direction(t, MotionKind::PanLeftToRight) == Direction::Right);
		CHECK(transition_direction(t, MotionKind::PanRightToLeft) == Direction::Left);
		CHECK(transition_direction(t, MotionKind::PanTopToBottom) == Direction::Down);
		CHECK(transition_direction(t, MotionKind::PanBottomToTop) == Direction::Up);
	}

	CHECK(effective_transition(Transition::SlideAdaptive, MotionKind::ZoomIn) ==
	      Transition::Fade);
	CHECK(effective_transition(Transition::SlideAdaptive, MotionKind::ZoomOut) ==
	      Transition::Fade);
	CHECK(effective_transition(Transition::SlideAdaptive, MotionKind::PanLeftToRight) ==
	      Transition::SlideOpposite);
	CHECK(effective_transition(Transition::SwipeAdaptive, MotionKind::ZoomOut) ==
	      Transition::Fade);
	CHECK(effective_transition(Transition::SwipeAdaptive, MotionKind::PanTopToBottom) ==
	      Transition::SwipeOpposite);
	CHECK(effective_transition(Transition::Slide, MotionKind::PanRightToLeft) ==
	      Transition::Slide);
	CHECK(effective_transition(Transition::Swipe, MotionKind::ZoomIn) == Transition::Swipe);
	CHECK_NEAR(eased_transition_progress(
			   effective_transition(Transition::SlideAdaptive, MotionKind::ZoomIn),
			   0.25),
		   0.25, kEps);
	CHECK_NEAR(eased_transition_progress(
			   effective_transition(Transition::SwipeAdaptive,
						MotionKind::PanTopToBottom),
			   0.25),
		   0.0625, kEps);
}

void test_extensions()
{
	CHECK(has_image_extension("photo.png"));
	CHECK(has_image_extension("/tmp/a.b/PHOTO.JPG"));
	CHECK(has_image_extension("/tmp/a.b/photo.JPEG"));
	CHECK(has_image_extension("C:\\pics\\photo.WebP"));
	CHECK(has_image_extension("x.gif"));
	CHECK(has_image_extension("x.bmp"));
	CHECK(has_image_extension("x.tga"));
	CHECK(has_image_extension("x.psd"));
	CHECK(!has_image_extension("x.txt"));
	CHECK(!has_image_extension("png"));
	CHECK(!has_image_extension("/tmp.png/file"));
	CHECK(!has_image_extension(""));
	CHECK(std::string(image_file_dialog_filter()).find("*.png") != std::string::npos);
}

void test_image_probe()
{
	const std::filesystem::path dir =
		std::filesystem::temp_directory_path() /
		("kb-probe-" + std::to_string(static_cast<long long>(
				       std::chrono::steady_clock::now().time_since_epoch().count())));
	std::filesystem::create_directories(dir);
	Dimensions dims;

	/* PNG */
	std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
	put_be32(png, 13);
	put_str(png, "IHDR");
	put_be32(png, 1920);
	put_be32(png, 1080);
	write_bytes(dir / "a.PNG", png);
	CHECK(probe_image_dimensions((dir / "a.PNG").string(), &dims));
	CHECK(dims == Dimensions{1920, 1080});

	/* GIF */
	std::vector<uint8_t> gif;
	put_str(gif, "GIF89a");
	put_le16(gif, 640);
	put_le16(gif, 480);
	write_bytes(dir / "a.gif", gif);
	CHECK(probe_image_dimensions((dir / "a.gif").string(), &dims));
	CHECK(dims == Dimensions{640, 480});

	/* BMP (top-down height is negative) */
	std::vector<uint8_t> bmp;
	put_str(bmp, "BM");
	put_le32(bmp, 0);
	put_le16(bmp, 0);
	put_le16(bmp, 0);
	put_le32(bmp, 54);
	put_le32(bmp, 40);
	put_le32(bmp, 800);
	put_le32(bmp, static_cast<uint32_t>(-600));
	write_bytes(dir / "a.bmp", bmp);
	CHECK(probe_image_dimensions((dir / "a.bmp").string(), &dims));
	CHECK(dims == Dimensions{800, 600});

	/* PSD */
	std::vector<uint8_t> psd;
	put_str(psd, "8BPS");
	put_be16(psd, 1);
	for (int i = 0; i < 6; ++i)
		psd.push_back(0);
	put_be16(psd, 3);
	put_be32(psd, 1200); /* height */
	put_be32(psd, 1600); /* width */
	put_be32(psd, 0);    /* color mode + padding to a full 26-byte header */
	write_bytes(dir / "a.psd", psd);
	CHECK(probe_image_dimensions((dir / "a.psd").string(), &dims));
	CHECK(dims == Dimensions{1600, 1200});

	/* WebP VP8X */
	std::vector<uint8_t> webp;
	put_str(webp, "RIFF");
	put_le32(webp, 0);
	put_str(webp, "WEBP");
	put_str(webp, "VP8X");
	put_le32(webp, 10);
	put_le32(webp, 0);
	put_le24(webp, 1999); /* width - 1 */
	put_le24(webp, 999);  /* height - 1 */
	write_bytes(dir / "x.webp", webp);
	CHECK(probe_image_dimensions((dir / "x.webp").string(), &dims));
	CHECK(dims == Dimensions{2000, 1000});

	/* WebP VP8L: width-1 in bits 0..13, height-1 in bits 14..27 */
	std::vector<uint8_t> webpl;
	put_str(webpl, "RIFF");
	put_le32(webpl, 0);
	put_str(webpl, "WEBP");
	put_str(webpl, "VP8L");
	put_le32(webpl, 0);
	webpl.push_back(0x2F);
	put_le32(webpl, static_cast<uint32_t>((320 - 1) | ((200 - 1) << 14)));
	write_bytes(dir / "l.webp", webpl);
	CHECK(probe_image_dimensions((dir / "l.webp").string(), &dims));
	CHECK(dims == Dimensions{320, 200});

	/* WebP VP8 (lossy) */
	std::vector<uint8_t> webpy;
	put_str(webpy, "RIFF");
	put_le32(webpy, 0);
	put_str(webpy, "WEBP");
	put_str(webpy, "VP8 ");
	put_le32(webpy, 10);
	webpy.push_back(0);
	webpy.push_back(0);
	webpy.push_back(0);
	webpy.push_back(0x9D);
	webpy.push_back(0x01);
	webpy.push_back(0x2A);
	put_le16(webpy, 640);
	put_le16(webpy, 360);
	write_bytes(dir / "y.webp", webpy);
	CHECK(probe_image_dimensions((dir / "y.webp").string(), &dims));
	CHECK(dims == Dimensions{640, 360});

	/* JPEG: APP0 segment followed by SOF0. */
	std::vector<uint8_t> jpeg = {0xFF, 0xD8};
	jpeg.push_back(0xFF);
	jpeg.push_back(0xE0);
	put_be16(jpeg, 16);
	for (int i = 0; i < 14; ++i)
		jpeg.push_back(0);
	jpeg.push_back(0xFF);
	jpeg.push_back(0xC0);
	put_be16(jpeg, 17);
	jpeg.push_back(8);
	put_be16(jpeg, 300);
	put_be16(jpeg, 400);
	jpeg.push_back(3);
	for (int i = 0; i < 9; ++i)
		jpeg.push_back(0);
	write_bytes(dir / "a.jpeg", jpeg);
	CHECK(probe_image_dimensions((dir / "a.jpeg").string(), &dims));
	CHECK(dims == Dimensions{400, 300});

	/* TGA truecolor */
	std::vector<uint8_t> tga(18, 0);
	tga[2] = 2;
	tga[12] = 0x20;
	tga[13] = 0x03; /* 800 */
	tga[14] = 0x1C;
	tga[15] = 0x02; /* 540 */
	tga[16] = 24;
	write_bytes(dir / "a.tga", tga);
	CHECK(probe_image_dimensions((dir / "a.tga").string(), &dims));
	CHECK(dims == Dimensions{800, 540});

	/* Malformed / missing files are rejected. */
	tga[2] = 99;
	write_bytes(dir / "bad.tga", tga);
	CHECK(!probe_image_dimensions((dir / "bad.tga").string(), &dims));
	write_bytes(dir / "bad.png", {1, 2, 3});
	CHECK(!probe_image_dimensions((dir / "bad.png").string(), &dims));
	CHECK(!probe_image_dimensions((dir / "missing.png").string(), &dims));
	CHECK(!probe_image_dimensions((dir / "a.png").string(), nullptr));

	std::filesystem::remove_all(dir);
}

} // namespace

int main()
{
	test_rng_and_shuffle();
	test_easing();
	test_output_size_and_durations();
	test_transition_direction();
	test_base_views();
	test_zoom_motion();
	test_zoom_random_direction_motion();
	test_zoom_alternating_direction_motion();
	test_pan_motion();
	test_random_motion_and_bounds();
	test_static_view_and_ids();
	test_extensions();
	test_image_probe();

	if (g_failures) {
		std::cerr << g_failures << " test assertion(s) failed\n";
		return 1;
	}
	std::cout << "All core tests passed\n";
	return 0;
}
