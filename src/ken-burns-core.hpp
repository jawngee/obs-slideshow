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

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kb {

constexpr int kMinSlideTimeMs = 50;
constexpr int kMaxSlideTimeMs = 3600000;
constexpr int kMinTransitionSpeedMs = 0;
constexpr int kMaxTransitionSpeedMs = 3600000;
constexpr double kMinZoomPercent = 100.0;
constexpr double kMaxZoomPercent = 300.0;
constexpr uint32_t kMaxOutputDimension = 16384;

enum class Transition {
	Cut = 0,
	Fade = 1,
	Swipe = 2,
	Slide = 3,
	SlideOpposite = 4,
	SwipeOpposite = 5,
	SlideAdaptive = 6,
	SwipeAdaptive = 7,
};

/*
 * Direction of a directional transition on screen. Left is the default:
 * content moves right-to-left (incoming appears from the right).
 */
enum class Direction {
	Left,
	Right,
	Up,
	Down,
};

enum class Motion {
	Random,
	ZoomIn,
	ZoomOut,
	ZoomRandomDirection,
	ZoomAlternatingDirection,
	PanLeftToRight,
	PanRightToLeft,
	PanHorizontalRandomDirection,
	PanHorizontalAlternatingDirection,
	PanTopToBottom,
	PanBottomToTop,
	PanVerticalRandomDirection,
	PanVerticalAlternatingDirection,
};

enum class ScaleMode {
	Fill,
	Fit,
};

enum class PlaybackBehavior {
	AlwaysPlay,
	StopRestart,
	PauseUnpause,
};

enum class SlideMode {
	Auto,
	Manual,
};

struct Config {
	bool ken_burns = true;
	double zoom_percent = 120.0;
	Motion motion = Motion::Random;
	bool ease = true;
	ScaleMode scale = ScaleMode::Fill;
	Transition transition = Transition::Fade;
	int slide_time_ms = 8000;
	int transition_speed_ms = 1000;
	bool loop = true;
	bool randomize = false;
	bool hide_when_done = false;
	PlaybackBehavior behavior = PlaybackBehavior::AlwaysPlay;
	SlideMode slide_mode = SlideMode::Auto;
	std::string custom_size = "Auto";
};

struct Dimensions {
	uint32_t width = 0;
	uint32_t height = 0;
};

inline bool operator==(const Dimensions &a, const Dimensions &b)
{
	return a.width == b.width && a.height == b.height;
}

/* Deterministic SplitMix64 stream used for slide selection and motion plans. */
class Rng {
public:
	explicit Rng(uint64_t seed = 0);
	uint64_t next_u64();
	double next_double();
	size_t next_below(size_t n);

private:
	uint64_t state_;
};

double clamp01(double value);
double cubic_ease_in_out(double t);
double eased_transition_progress(Transition transition, double linear_progress);

/* Resolves "Auto", "16:9"-style aspect strings, and "1920x1080" custom sizes. */
Dimensions resolve_output_size(const Dimensions &auto_size, const std::string &custom_size);
Dimensions max_dimensions(const std::vector<Dimensions> &sizes);

int normalized_slide_time_ms(const Config &config);
int normalized_transition_speed_ms(const Config &config);
bool uses_transition(const Config &config);
/* Time from a slide becoming current until the transition to the next begins. */
double slide_interval_seconds(const Config &config);
/* Full visible/motion lifetime, including the transition out when present. */
double slide_duration_seconds(const Config &config);
double transition_duration_seconds(const Config &config);

struct Camera {
	double u = 0.5;
	double v = 0.5;
	double zoom = 1.0;
};

struct View {
	double center_u = 0.5;
	double center_v = 0.5;
	double size_u = 1.0;
	double size_v = 1.0;
};

enum class MotionKind {
	ZoomIn,
	ZoomOut,
	PanLeftToRight,
	PanRightToLeft,
	PanTopToBottom,
	PanBottomToTop,
};

struct MotionPlan {
	MotionKind kind = MotionKind::ZoomIn;
	Camera start;
	Camera end;
	double max_zoom = 1.0;
	bool ease = true;
	/* True when the plan represents a real move (false for static/invalid input). */
	bool active = false;
};

/*
 * Base viewport at zoom 1. Fill uses cover scaling (viewport never exceeds the
 * image); Fit uses contain scaling (viewport can exceed the image on one axis).
 */
View base_view(const Dimensions &image, const Dimensions &output, ScaleMode scale);

/*
 * Builds a deterministic motion plan. Random chooses one of the six concrete
 * motions and a random focus point; *RandomDirection modes consume one draw
 * to pick between their two directions. *AlternatingDirection modes choose
 * the second direction when alternate_direction is true and the first
 * otherwise. Explicit non-random plans otherwise ignore rng. resolved_kind
 * (optional) receives the concrete motion selected.
 */
MotionPlan make_motion_plan(Motion requested, double zoom_percent, const Dimensions &image,
			    const Dimensions &output, ScaleMode scale, bool ease, Rng &rng,
			    MotionKind *resolved_kind = nullptr, bool alternate_direction = false);

/* Evaluates the camera at progress [0, 1] and returns the viewport to sample. */
View evaluate_motion(const MotionPlan &plan, double progress, const Dimensions &image,
		     const Dimensions &output, ScaleMode scale);

/* Viewport for a still image (Ken Burns disabled). */
View static_view(const Dimensions &image, const Dimensions &output, ScaleMode scale);

std::vector<size_t> shuffled_indices(size_t count, Rng &rng);

bool has_image_extension(const std::string &path);
const char *image_file_dialog_filter();

const char *transition_id(Transition transition);
Transition transition_from_id(const std::string &id);
/*
 * Returns the screen direction for a transition. Slide/Swipe always use the
 * default Direction::Left. SlideOpposite/SwipeOpposite use the direction
 * opposite to the resolved pan (for example PanLeftToRight uses a right-to-left
 * transition); zoom motions and non-directional transitions use Direction::Left.
 */
Direction transition_direction(Transition transition, MotionKind slide_motion);
/*
 * Resolves adaptive transitions: SlideAdaptive/SwipeAdaptive fall back to Fade
 * when slide_motion is a zoom, and otherwise behave like SlideOpposite/
 * SwipeOpposite. Other transition modes are returned unchanged.
 */
Transition effective_transition(Transition transition, MotionKind slide_motion);
const char *motion_id(Motion motion);
Motion motion_from_id(const std::string &id);
const char *scale_mode_id(ScaleMode mode);
ScaleMode scale_mode_from_id(const std::string &id);
const char *behavior_id(PlaybackBehavior behavior);
PlaybackBehavior behavior_from_id(const std::string &id);
const char *slide_mode_id(SlideMode mode);
SlideMode slide_mode_from_id(const std::string &id);

} // namespace kb
