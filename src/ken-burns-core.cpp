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

#include "ken-burns-core.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>

namespace kb {

namespace {

constexpr double kDefaultZoomPercent = 120.0;

bool iequals(const std::string &a, const char *b)
{
	size_t i = 0;
	for (; i < a.size() && b[i] != '\0'; ++i) {
		if (std::tolower(static_cast<unsigned char>(a[i])) !=
		    std::tolower(static_cast<unsigned char>(b[i])))
			return false;
	}
	return i == a.size() && b[i] == '\0';
}

std::string trim(const std::string &value)
{
	size_t begin = 0;
	while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin])))
		++begin;
	size_t end = value.size();
	while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])))
		--end;
	return value.substr(begin, end - begin);
}

uint32_t clamp_dimension(double value)
{
	if (!(value >= 1.0))
		return 1;
	if (value > static_cast<double>(kMaxOutputDimension))
		return kMaxOutputDimension;
	return static_cast<uint32_t>(std::llround(value));
}

bool parse_size(const std::string &text, uint32_t *first, uint32_t *second, char *separator)
{
	if (text.empty() || text.find('-') != std::string::npos)
		return false;
	std::istringstream stream(text);
	unsigned long long a = 0;
	unsigned long long b = 0;
	char sep = 0;
	if (!(stream >> a >> sep >> b))
		return false;
	if (sep != 'x' && sep != 'X' && sep != ':')
		return false;
	std::string rest;
	if (stream >> rest)
		return false;
	if (a == 0 || b == 0 || a > std::numeric_limits<uint32_t>::max() ||
	    b > std::numeric_limits<uint32_t>::max())
		return false;
	*first = static_cast<uint32_t>(a);
	*second = static_cast<uint32_t>(b);
	*separator = sep;
	return true;
}

double clamp_center(double center, double view_size)
{
	constexpr double kEps = 1e-9;
	if (view_size >= 1.0 - kEps)
		return 0.5;
	const double half = view_size * 0.5;
	return std::clamp(center, half, 1.0 - half);
}

double base_size_u(double image_aspect, double output_aspect, ScaleMode scale)
{
	if (scale == ScaleMode::Fill)
		return std::min(1.0, output_aspect / image_aspect);
	return std::max(1.0, output_aspect / image_aspect);
}

double base_size_v(double image_aspect, double output_aspect, ScaleMode scale)
{
	if (scale == ScaleMode::Fill)
		return std::min(1.0, image_aspect / output_aspect);
	return std::max(1.0, image_aspect / output_aspect);
}

void center_range(double view_size, double *lo, double *hi)
{
	constexpr double kEps = 1e-9;
	if (view_size >= 1.0 - kEps) {
		*lo = 0.5;
		*hi = 0.5;
		return;
	}
	*lo = view_size * 0.5;
	*hi = 1.0 - view_size * 0.5;
}

double random_range(Rng &rng, double lo, double hi)
{
	if (!(hi > lo))
		return 0.5;
	return lo + (hi - lo) * rng.next_double();
}

Camera full_camera()
{
	return Camera{0.5, 0.5, 1.0};
}

} // namespace

Rng::Rng(uint64_t seed) : state_(seed) {}

uint64_t Rng::next_u64()
{
	state_ += 0x9E3779B97F4A7C15ULL;
	uint64_t z = state_;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

double Rng::next_double()
{
	return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
}

size_t Rng::next_below(size_t n)
{
	if (n <= 1)
		return 0;
	const uint64_t bound = static_cast<uint64_t>(n);
	const uint64_t threshold = (0ULL - bound) % bound;
	for (;;) {
		const uint64_t value = next_u64();
		if (value >= threshold)
			return static_cast<size_t>(value % bound);
	}
}

double clamp01(double value)
{
	if (!(value > 0.0))
		return 0.0;
	if (value >= 1.0)
		return 1.0;
	return value;
}

double cubic_ease_in_out(double t)
{
	t = clamp01(t);
	if (t < 0.5)
		return 4.0 * t * t * t;
	const double f = 2.0 * t - 2.0;
	return 0.5 * f * f * f + 1.0;
}

double eased_transition_progress(Transition transition, double linear_progress)
{
	linear_progress = clamp01(linear_progress);
	if (transition == Transition::Swipe || transition == Transition::Slide ||
	    transition == Transition::SwipeOpposite || transition == Transition::SlideOpposite)
		return cubic_ease_in_out(linear_progress);
	return linear_progress;
}

Dimensions resolve_output_size(const Dimensions &auto_size, const std::string &custom_size)
{
	const std::string text = trim(custom_size);
	uint32_t first = 0;
	uint32_t second = 0;
	char separator = 0;
	if (text.empty() || iequals(text, "auto") || !parse_size(text, &first, &second, &separator))
		return auto_size;

	if (separator == ':') {
		if (auto_size.width == 0 || auto_size.height == 0)
			return auto_size;
		const double old_aspect = static_cast<double>(auto_size.width) / auto_size.height;
		const double new_aspect = static_cast<double>(first) / second;
		Dimensions out = auto_size;
		if (std::fabs(old_aspect - new_aspect) > 1e-6) {
			if (new_aspect > old_aspect)
				out.width = clamp_dimension(static_cast<double>(auto_size.height) * new_aspect);
			else
				out.height = clamp_dimension(static_cast<double>(auto_size.width) / new_aspect);
		}
		out.width = std::clamp(out.width, 1u, kMaxOutputDimension);
		out.height = std::clamp(out.height, 1u, kMaxOutputDimension);
		return out;
	}

	return Dimensions{std::clamp(first, 1u, kMaxOutputDimension),
			  std::clamp(second, 1u, kMaxOutputDimension)};
}

Dimensions max_dimensions(const std::vector<Dimensions> &sizes)
{
	Dimensions result;
	for (const Dimensions &size : sizes) {
		result.width = std::max(result.width, size.width);
		result.height = std::max(result.height, size.height);
	}
	return result;
}

int normalized_slide_time_ms(const Config &config)
{
	int value = std::clamp(config.slide_time_ms, kMinSlideTimeMs, kMaxSlideTimeMs);
	if (config.transition != Transition::Cut)
		value = std::max(value, 100);
	return value;
}

int normalized_transition_speed_ms(const Config &config)
{
	return std::clamp(config.transition_speed_ms, kMinTransitionSpeedMs, kMaxTransitionSpeedMs);
}

bool uses_transition(const Config &config)
{
	return config.transition != Transition::Cut && normalized_transition_speed_ms(config) > 0;
}

double slide_interval_seconds(const Config &config)
{
	return static_cast<double>(normalized_slide_time_ms(config)) / 1000.0;
}

double slide_duration_seconds(const Config &config)
{
	double seconds = slide_interval_seconds(config);
	if (uses_transition(config))
		seconds += transition_duration_seconds(config);
	return seconds;
}

double transition_duration_seconds(const Config &config)
{
	if (!uses_transition(config))
		return 0.0;
	return static_cast<double>(normalized_transition_speed_ms(config)) / 1000.0;
}

View base_view(const Dimensions &image, const Dimensions &output, ScaleMode scale)
{
	View view;
	if (image.width == 0 || image.height == 0 || output.width == 0 || output.height == 0)
		return view;

	const double image_aspect = static_cast<double>(image.width) / image.height;
	const double output_aspect = static_cast<double>(output.width) / output.height;
	view.size_u = base_size_u(image_aspect, output_aspect, scale);
	view.size_v = base_size_v(image_aspect, output_aspect, scale);
	return view;
}

MotionPlan make_motion_plan(Motion requested, double zoom_percent, const Dimensions &image,
			    const Dimensions &output, ScaleMode scale, bool ease, Rng &rng,
			    MotionKind *resolved_kind, bool alternate_direction)
{
	MotionPlan plan;
	plan.ease = ease;
	plan.start = full_camera();
	plan.end = full_camera();

	const double safe_zoom = std::isfinite(zoom_percent) ? zoom_percent : kDefaultZoomPercent;
	const double zoom = std::clamp(safe_zoom, kMinZoomPercent, kMaxZoomPercent) / 100.0;
	plan.max_zoom = zoom;
	plan.start.zoom = 1.0;
	plan.end.zoom = 1.0;

	if (image.width == 0 || image.height == 0 || output.width == 0 || output.height == 0) {
		if (resolved_kind)
			*resolved_kind = MotionKind::ZoomIn;
		plan.kind = MotionKind::ZoomIn;
		return plan;
	}

	const View base = base_view(image, output, scale);
	const double view_u = base.size_u / zoom;
	const double view_v = base.size_v / zoom;
	double u_lo = 0.5, u_hi = 0.5, v_lo = 0.5, v_hi = 0.5;
	center_range(view_u, &u_lo, &u_hi);
	center_range(view_v, &v_lo, &v_hi);

	const bool random_focus = requested == Motion::Random;
	MotionKind kind = MotionKind::ZoomIn;
	switch (requested) {
	case Motion::Random:
		/* Six concrete motions; ordering doubles as the kind enum. */
		kind = static_cast<MotionKind>(rng.next_below(6));
		break;
	case Motion::ZoomIn:
		kind = MotionKind::ZoomIn;
		break;
	case Motion::ZoomOut:
		kind = MotionKind::ZoomOut;
		break;
	case Motion::ZoomRandomDirection:
		kind = rng.next_below(2) == 0 ? MotionKind::ZoomIn : MotionKind::ZoomOut;
		break;
	case Motion::ZoomAlternatingDirection:
		kind = alternate_direction ? MotionKind::ZoomOut : MotionKind::ZoomIn;
		break;
	case Motion::PanLeftToRight:
		kind = MotionKind::PanLeftToRight;
		break;
	case Motion::PanRightToLeft:
		kind = MotionKind::PanRightToLeft;
		break;
	case Motion::PanHorizontalRandomDirection:
		kind = rng.next_below(2) == 0 ? MotionKind::PanLeftToRight
					     : MotionKind::PanRightToLeft;
		break;
	case Motion::PanHorizontalAlternatingDirection:
		kind = alternate_direction ? MotionKind::PanRightToLeft
					   : MotionKind::PanLeftToRight;
		break;
	case Motion::PanTopToBottom:
		kind = MotionKind::PanTopToBottom;
		break;
	case Motion::PanBottomToTop:
		kind = MotionKind::PanBottomToTop;
		break;
	case Motion::PanVerticalRandomDirection:
		kind = rng.next_below(2) == 0 ? MotionKind::PanTopToBottom
					     : MotionKind::PanBottomToTop;
		break;
	case Motion::PanVerticalAlternatingDirection:
		kind = alternate_direction ? MotionKind::PanBottomToTop
					   : MotionKind::PanTopToBottom;
		break;
	}
	plan.kind = kind;
	if (resolved_kind)
		*resolved_kind = kind;

	/* Explicit zooms aim at the center; Random zooms drift toward a random point. */
	const Camera focus{random_focus ? random_range(rng, u_lo, u_hi) : 0.5,
			   random_focus ? random_range(rng, v_lo, v_hi) : 0.5, zoom};

	switch (kind) {
	case MotionKind::ZoomIn:
		plan.start = full_camera();
		plan.end = Camera{focus.u, focus.v, zoom};
		plan.active = zoom > 1.0 + 1e-9;
		break;
	case MotionKind::ZoomOut:
		plan.start = Camera{focus.u, focus.v, zoom};
		plan.end = full_camera();
		plan.active = zoom > 1.0 + 1e-9;
		break;
	case MotionKind::PanLeftToRight:
	case MotionKind::PanRightToLeft:
	case MotionKind::PanTopToBottom:
	case MotionKind::PanBottomToTop: {
		const double perp_u = random_focus ? random_range(rng, u_lo, u_hi) : 0.5;
		const double perp_v = random_focus ? random_range(rng, v_lo, v_hi) : 0.5;
		const Camera panned_left{u_lo, perp_v, zoom};
		const Camera panned_right{u_hi, perp_v, zoom};
		const Camera panned_top{perp_u, v_lo, zoom};
		const Camera panned_bottom{perp_u, v_hi, zoom};
		switch (kind) {
		case MotionKind::PanLeftToRight:
			plan.start = panned_left;
			plan.end = panned_right;
			plan.active = (u_hi - u_lo) > 1e-6;
			break;
		case MotionKind::PanRightToLeft:
			plan.start = panned_right;
			plan.end = panned_left;
			plan.active = (u_hi - u_lo) > 1e-6;
			break;
		case MotionKind::PanTopToBottom:
			plan.start = panned_top;
			plan.end = panned_bottom;
			plan.active = (v_hi - v_lo) > 1e-6;
			break;
		case MotionKind::PanBottomToTop:
			plan.start = panned_bottom;
			plan.end = panned_top;
			plan.active = (v_hi - v_lo) > 1e-6;
			break;
		default:
			break;
		}
		break;
	}
	}

	return plan;
}

View static_view(const Dimensions &image, const Dimensions &output, ScaleMode scale)
{
	return base_view(image, output, scale);
}

View evaluate_motion(const MotionPlan &plan, double progress, const Dimensions &image,
		     const Dimensions &output, ScaleMode scale)
{
	View view = base_view(image, output, scale);
	if (image.width == 0 || image.height == 0 || output.width == 0 || output.height == 0)
		return view;

	const double t = clamp01(progress);
	const double eased = plan.ease ? cubic_ease_in_out(t) : t;
	Camera camera;
	camera.u = plan.start.u + (plan.end.u - plan.start.u) * eased;
	camera.v = plan.start.v + (plan.end.v - plan.start.v) * eased;
	camera.zoom = plan.start.zoom + (plan.end.zoom - plan.start.zoom) * eased;

	if (!(camera.zoom >= 1.0))
		camera.zoom = 1.0;
	const double size_u = view.size_u / camera.zoom;
	const double size_v = view.size_v / camera.zoom;

	view.center_u = clamp_center(camera.u, size_u);
	view.center_v = clamp_center(camera.v, size_v);
	view.size_u = size_u;
	view.size_v = size_v;
	return view;
}

std::vector<size_t> shuffled_indices(size_t count, Rng &rng)
{
	std::vector<size_t> order(count);
	for (size_t i = 0; i < count; ++i)
		order[i] = i;
	for (size_t i = count; i > 1; --i) {
		const size_t j = rng.next_below(i);
		std::swap(order[i - 1], order[j]);
	}
	return order;
}

bool has_image_extension(const std::string &path)
{
	const size_t dot = path.find_last_of('.');
	const size_t slash = path.find_last_of("/\\");
	if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
		return false;
	const std::string ext = path.substr(dot);
	return iequals(ext, ".bmp") || iequals(ext, ".tga") || iequals(ext, ".png") ||
	       iequals(ext, ".jpeg") || iequals(ext, ".jpg") || iequals(ext, ".gif") ||
	       iequals(ext, ".psd") || iequals(ext, ".webp")
#ifdef _WIN32
	       || iequals(ext, ".jxr")
#endif
		;
}

const char *image_file_dialog_filter()
{
#ifdef _WIN32
	return "Image files (*.bmp *.tga *.png *.jpeg *.jpg *.jxr *.gif *.psd *.webp)";
#else
	return "Image files (*.bmp *.tga *.png *.jpeg *.jpg *.gif *.psd *.webp)";
#endif
}

const char *transition_id(Transition transition)
{
	switch (transition) {
	case Transition::Cut:
		return "cut";
	case Transition::Swipe:
		return "swipe";
	case Transition::Slide:
		return "slide";
	case Transition::SlideOpposite:
		return "slide_opposite";
	case Transition::SwipeOpposite:
		return "swipe_opposite";
	case Transition::SlideAdaptive:
		return "slide_adaptive";
	case Transition::SwipeAdaptive:
		return "swipe_adaptive";
	case Transition::Fade:
	default:
		return "fade";
	}
}

Transition transition_from_id(const std::string &id)
{
	if (iequals(id, "cut"))
		return Transition::Cut;
	if (iequals(id, "swipe"))
		return Transition::Swipe;
	if (iequals(id, "slide"))
		return Transition::Slide;
	if (iequals(id, "slide_opposite"))
		return Transition::SlideOpposite;
	if (iequals(id, "swipe_opposite"))
		return Transition::SwipeOpposite;
	if (iequals(id, "slide_adaptive"))
		return Transition::SlideAdaptive;
	if (iequals(id, "swipe_adaptive"))
		return Transition::SwipeAdaptive;
	return Transition::Fade;
}

Transition effective_transition(Transition transition, MotionKind slide_motion)
{
	const bool zoom = slide_motion == MotionKind::ZoomIn || slide_motion == MotionKind::ZoomOut;
	if (transition == Transition::SlideAdaptive)
		return zoom ? Transition::Fade : Transition::SlideOpposite;
	if (transition == Transition::SwipeAdaptive)
		return zoom ? Transition::Fade : Transition::SwipeOpposite;
	return transition;
}

Direction transition_direction(Transition transition, MotionKind slide_motion)
{
	transition = effective_transition(transition, slide_motion);
	if (transition != Transition::SlideOpposite && transition != Transition::SwipeOpposite)
		return Direction::Left;

	/*
	 * Pan modes move the viewport across the photo while the image content
	 * drifts the other way. Opposite transitions travel opposite that visual
	 * content motion. Zooms have no direction and use the default right-to-left.
	 */
	switch (slide_motion) {
	case MotionKind::PanLeftToRight:
		return Direction::Right;
	case MotionKind::PanRightToLeft:
		return Direction::Left;
	case MotionKind::PanTopToBottom:
		return Direction::Down;
	case MotionKind::PanBottomToTop:
		return Direction::Up;
	case MotionKind::ZoomIn:
	case MotionKind::ZoomOut:
	default:
		return Direction::Left;
	}
}

const char *motion_id(Motion motion)
{
	switch (motion) {
	case Motion::ZoomIn:
		return "zoom_in";
	case Motion::ZoomOut:
		return "zoom_out";
	case Motion::ZoomRandomDirection:
		return "zoom_random_direction";
	case Motion::ZoomAlternatingDirection:
		return "zoom_alternating_direction";
	case Motion::PanLeftToRight:
		return "pan_left_to_right";
	case Motion::PanRightToLeft:
		return "pan_right_to_left";
	case Motion::PanHorizontalRandomDirection:
		return "pan_horizontal_random_direction";
	case Motion::PanHorizontalAlternatingDirection:
		return "pan_horizontal_alternating_direction";
	case Motion::PanTopToBottom:
		return "pan_top_to_bottom";
	case Motion::PanBottomToTop:
		return "pan_bottom_to_top";
	case Motion::PanVerticalRandomDirection:
		return "pan_vertical_random_direction";
	case Motion::PanVerticalAlternatingDirection:
		return "pan_vertical_alternating_direction";
	case Motion::Random:
	default:
		return "random";
	}
}

Motion motion_from_id(const std::string &id)
{
	if (iequals(id, "zoom_in"))
		return Motion::ZoomIn;
	if (iequals(id, "zoom_out"))
		return Motion::ZoomOut;
	if (iequals(id, "zoom_random_direction"))
		return Motion::ZoomRandomDirection;
	if (iequals(id, "zoom_alternating_direction"))
		return Motion::ZoomAlternatingDirection;
	if (iequals(id, "pan_left_to_right"))
		return Motion::PanLeftToRight;
	if (iequals(id, "pan_right_to_left"))
		return Motion::PanRightToLeft;
	if (iequals(id, "pan_horizontal_random_direction"))
		return Motion::PanHorizontalRandomDirection;
	if (iequals(id, "pan_horizontal_alternating_direction"))
		return Motion::PanHorizontalAlternatingDirection;
	if (iequals(id, "pan_top_to_bottom"))
		return Motion::PanTopToBottom;
	if (iequals(id, "pan_bottom_to_top"))
		return Motion::PanBottomToTop;
	if (iequals(id, "pan_vertical_random_direction"))
		return Motion::PanVerticalRandomDirection;
	if (iequals(id, "pan_vertical_alternating_direction"))
		return Motion::PanVerticalAlternatingDirection;
	/* Migrate motion IDs saved by 1.0.0. */
	if (iequals(id, "zoom_in_or_out"))
		return Motion::ZoomRandomDirection;
	if (iequals(id, "zoom_in_then_out"))
		return Motion::ZoomAlternatingDirection;
	return Motion::Random;
}

const char *scale_mode_id(ScaleMode mode)
{
	return mode == ScaleMode::Fit ? "fit" : "fill";
}

ScaleMode scale_mode_from_id(const std::string &id)
{
	return iequals(id, "fit") ? ScaleMode::Fit : ScaleMode::Fill;
}

const char *behavior_id(PlaybackBehavior behavior)
{
	switch (behavior) {
	case PlaybackBehavior::StopRestart:
		return "stop_restart";
	case PlaybackBehavior::PauseUnpause:
		return "pause_unpause";
	case PlaybackBehavior::AlwaysPlay:
	default:
		return "always_play";
	}
}

PlaybackBehavior behavior_from_id(const std::string &id)
{
	if (iequals(id, "stop_restart"))
		return PlaybackBehavior::StopRestart;
	if (iequals(id, "pause_unpause"))
		return PlaybackBehavior::PauseUnpause;
	return PlaybackBehavior::AlwaysPlay;
}

const char *slide_mode_id(SlideMode mode)
{
	return mode == SlideMode::Manual ? "mode_manual" : "mode_auto";
}

SlideMode slide_mode_from_id(const std::string &id)
{
	return iequals(id, "mode_manual") ? SlideMode::Manual : SlideMode::Auto;
}

} // namespace kb
