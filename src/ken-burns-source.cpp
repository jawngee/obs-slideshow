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

#include "ken-burns-source.hpp"

#include "image-probe.hpp"
#include "ken-burns-core.hpp"

#include <graphics/image-file.h>
#include <graphics/vec2.h>
#include <plugin-support.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/task.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace kb;

#define KB_TEXT(text) obs_module_text("KenBurns." text)
#define KB_LOG(level, self, format, ...) \
	blog(level, "[obs-ken-burns-slideshow: '%s'] " format, obs_source_get_name((self)->source), __VA_ARGS__)

/* Setting keys. Shared keys intentionally match OBS' built-in Image Slideshow. */
constexpr const char *S_FILES = "files";
constexpr const char *S_KB_ENABLED = "ken_burns";
constexpr const char *S_KB_ZOOM = "kb_zoom";
constexpr const char *S_KB_MOTION = "kb_motion";
constexpr const char *S_KB_EASE = "kb_ease";
constexpr const char *S_KB_SCALE = "kb_scale";
constexpr const char *S_TRANSITION = "transition";
constexpr const char *S_SLIDE_TIME = "slide_time";
constexpr const char *S_TR_SPEED = "transition_speed";
constexpr const char *S_LOOP = "loop";
constexpr const char *S_HIDE = "hide";
constexpr const char *S_RANDOMIZE = "randomize";
constexpr const char *S_BEHAVIOR = "playback_behavior";
constexpr const char *S_MODE = "slide_mode";
constexpr const char *S_CUSTOM_SIZE = "use_custom_size";

constexpr size_t kMaxCacheEntries = 4;
constexpr uint64_t kMaxCacheBytes = 512ULL * 1024ULL * 1024ULL;
constexpr double kDefaultZoomPercent = 120.0;

const char *kKenBurnsEffect = R"EFFECT(
uniform float4x4 ViewProj;
uniform texture2d tex_a;
uniform texture2d tex_b;
uniform float2 center_a;
uniform float2 size_a;
uniform float2 center_b;
uniform float2 size_b;
uniform float2 slide_dir;
uniform float progress;
uniform float transition_type;
uniform float state;

sampler_state def_sampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertInOut {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertInOut VSDefault(VertInOut vert_in)
{
	VertInOut vert_out;
	vert_out.pos = mul(float4(vert_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv  = vert_in.uv;
	return vert_out;
}

float4 KB_B(float2 p)
{
	float2 uv = center_b + (p - 0.5) * size_b;
	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
		return float4(0.0, 0.0, 0.0, 0.0);
	return tex_b.Sample(def_sampler, uv);
}

float4 KB_A(float2 p)
{
	float2 uv = center_a + (p - 0.5) * size_a;
	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
		return float4(0.0, 0.0, 0.0, 0.0);
	return tex_a.Sample(def_sampler, uv);
}

float4 PSKenBurns(VertInOut vert_in) : TARGET
{
	float2 p = vert_in.uv;

	if (state < 0.5)
		return KB_B(p);

	float s = dot(p, slide_dir);
	float max_s = max(slide_dir.x, 0.0) + max(slide_dir.y, 0.0);
	float edge = max_s - progress;

	if (state < 1.5) {
		if (transition_type < 0.5) {
			float4 a = KB_A(p);
			float4 b = KB_B(p);
			return lerp(a, b, progress);
		}
		if (transition_type < 1.5) {
			if (s > edge)
				return KB_B(p);
			return KB_A(p);
		}
		float2 uv_a = p + slide_dir * progress;
		if (uv_a.x >= 0.0 && uv_a.x <= 1.0 && uv_a.y >= 0.0 && uv_a.y <= 1.0)
			return KB_A(uv_a);
		return KB_B(p - slide_dir * (1.0 - progress));
	}

	if (transition_type < 0.5)
		return KB_B(p) * (1.0 - progress);

	if (transition_type < 1.5) {
		if (s < edge)
			return KB_B(p);
		return float4(0.0, 0.0, 0.0, 0.0);
	}

	float2 q = p + slide_dir * progress;
	if (q.x >= 0.0 && q.x <= 1.0 && q.y >= 0.0 && q.y <= 1.0)
		return KB_B(q);
	return float4(0.0, 0.0, 0.0, 0.0);
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(vert_in);
		pixel_shader  = PSKenBurns(vert_in);
	}
}
)EFFECT";

struct FileItem {
	std::string path;
	Dimensions dims;
};

struct SlideState {
	bool active = false;
	size_t index = 0;
	std::string path;
	Dimensions dims;
	double elapsed = 0.0;
	double interval = 0.0; /* Time until the next slide change starts. */
	double duration = 0.0; /* Full visible/motion lifetime, including transition out. */
	bool use_plan = false;
	MotionPlan plan;
};

struct Events {
	bool slide_changed = false;
	size_t index = 0;
	std::string path;
	bool ended = false;
	uint64_t preload_generation = 0;
	std::vector<std::string> preload_paths;
};

struct PreloadJob {
	std::string path;
	uint64_t generation = 0;
	gs_image_file_ex_t image{};
	std::atomic<int> status{0}; /* 0 pending, 1 decoded, 2 failed */
	std::atomic<bool> cancelled{false};

	~PreloadJob()
	{
		if (image.loaded) {
			/* Jobs never own a GPU texture: render either zeros image after
			 * moving it into the cache or frees it explicitly. */
			gs_image_file_ex_free(&image);
		}
	}
};

struct PreloadTaskParam {
	std::shared_ptr<PreloadJob> job;
};

void preload_worker(void *param)
{
	auto *context = static_cast<PreloadTaskParam *>(param);
	std::shared_ptr<PreloadJob> job = std::move(context->job);
	delete context;
	if (!job || job->cancelled.load(std::memory_order_acquire))
		return;

	gs_image_file_ex_init(&job->image, job->path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY_SRGB);
	if (job->cancelled.load(std::memory_order_acquire))
		return;
	job->status.store(job->image.loaded ? 1 : 2, std::memory_order_release);
}

/*
 * Decodes upcoming images on a worker thread. Decoding is CPU-only
 * (gs_image_file_ex_init); texture creation stays on the graphics thread.
 */
class Preloader {
public:
	Preloader() : queue_(os_task_queue_create()) {}

	~Preloader() { shutdown(); }

	Preloader(const Preloader &) = delete;
	Preloader &operator=(const Preloader &) = delete;

	void shutdown()
	{
		os_task_queue_t *queue = nullptr;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			queue = queue_;
			queue_ = nullptr;
		}
		if (queue)
			os_task_queue_destroy(queue);
		std::lock_guard<std::mutex> lock(mutex_);
		jobs_.clear();
		tracked_.clear();
	}

	void enqueue(const std::string &path, uint64_t generation)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!queue_)
			return;
		const Key key{generation, path};
		if (tracked_.count(key))
			return;

		auto job = std::make_shared<PreloadJob>();
		job->path = path;
		job->generation = generation;
		tracked_.insert(key);
		jobs_.push_back(job);

		auto *param = new PreloadTaskParam{job};
		if (!os_task_queue_queue_task(queue_, preload_worker, param)) {
			delete param;
			jobs_.pop_back();
			tracked_.erase(key);
		}
	}

	/* Returns current-generation jobs that finished decoding (or failed). */
	std::vector<std::shared_ptr<PreloadJob>> take_finished(uint64_t generation)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		std::vector<std::shared_ptr<PreloadJob>> finished;
		for (auto it = jobs_.begin(); it != jobs_.end();) {
			const std::shared_ptr<PreloadJob> &job = *it;
			if (job->generation != generation) {
				job->cancelled.store(true, std::memory_order_release);
				tracked_.erase(Key{job->generation, job->path});
				it = jobs_.erase(it);
				continue;
			}
			const int status = job->status.load(std::memory_order_acquire);
			if (status == 1 || status == 2) {
				finished.push_back(job);
				it = jobs_.erase(it);
				continue;
			}
			++it;
		}
		return finished;
	}

	/* Stop tracking a path so it can be enqueued again later. */
	void forget(uint64_t generation, const std::string &path)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		tracked_.erase(Key{generation, path});
	}

private:
	using Key = std::pair<uint64_t, std::string>;

	os_task_queue_t *queue_ = nullptr;
	std::mutex mutex_;
	std::vector<std::shared_ptr<PreloadJob>> jobs_;
	std::set<Key> tracked_;
};

struct CacheEntry {
	std::string path;
	uint64_t generation = 0;
	gs_image_file_ex_t image{};
	bool failed = false;
	uint64_t last_used = 0;
	uint64_t last_gif_time_ns = 0;
	uint64_t bytes = 0;
};

struct EffectParams {
	gs_eparam_t *tex_a = nullptr;
	gs_eparam_t *tex_b = nullptr;
	gs_eparam_t *center_a = nullptr;
	gs_eparam_t *size_a = nullptr;
	gs_eparam_t *center_b = nullptr;
	gs_eparam_t *size_b = nullptr;
	gs_eparam_t *slide_dir = nullptr;
	gs_eparam_t *progress = nullptr;
	gs_eparam_t *transition_type = nullptr;
	gs_eparam_t *state = nullptr;
};

struct RenderSnapshot {
	uint64_t generation = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	bool show = false;
	bool has_previous = false;
	std::string current_path;
	std::string previous_path;
	View current_view;
	View previous_view;
	int state = 0; /* 0: single, 1: previous -> current, 2: current -> transparent */
	Transition transition = Transition::Fade;
	Direction direction = Direction::Left;
	double progress = 0.0;
};

float transition_type_code(Transition transition)
{
	switch (transition) {
	case Transition::Swipe:
	case Transition::SwipeOpposite:
	case Transition::SwipeAdaptive:
		return 1.0f;
	case Transition::Slide:
	case Transition::SlideOpposite:
	case Transition::SlideAdaptive:
		return 2.0f;
	case Transition::Fade:
	case Transition::Cut:
	default:
		return 0.0f;
	}
}

std::string join_path(const std::string &dir, const char *name)
{
	std::string result = dir;
	if (!result.empty() && result.back() != '/' && result.back() != '\\')
		result.push_back('/');
	result += name;
	return result;
}

Config config_from_settings(obs_data_t *settings)
{
	Config cfg;
	cfg.ken_burns = obs_data_get_bool(settings, S_KB_ENABLED);
	const double zoom = obs_data_get_double(settings, S_KB_ZOOM);
	cfg.zoom_percent = std::isfinite(zoom) ? zoom : kDefaultZoomPercent;
	cfg.motion = motion_from_id(obs_data_get_string(settings, S_KB_MOTION));
	cfg.ease = obs_data_get_bool(settings, S_KB_EASE);
	cfg.scale = scale_mode_from_id(obs_data_get_string(settings, S_KB_SCALE));
	cfg.transition = transition_from_id(obs_data_get_string(settings, S_TRANSITION));
	cfg.slide_time_ms = static_cast<int>(
		std::clamp<long long>(obs_data_get_int(settings, S_SLIDE_TIME), -1000000LL, 100000000LL));
	cfg.transition_speed_ms = static_cast<int>(std::clamp<long long>(
		obs_data_get_int(settings, S_TR_SPEED), -1000000LL, 100000000LL));
	cfg.loop = obs_data_get_bool(settings, S_LOOP);
	cfg.randomize = obs_data_get_bool(settings, S_RANDOMIZE);
	cfg.hide_when_done = obs_data_get_bool(settings, S_HIDE);
	cfg.behavior = behavior_from_id(obs_data_get_string(settings, S_BEHAVIOR));
	cfg.slide_mode = slide_mode_from_id(obs_data_get_string(settings, S_MODE));
	const char *custom_size = obs_data_get_string(settings, S_CUSTOM_SIZE);
	cfg.custom_size = custom_size ? custom_size : "Auto";
	return cfg;
}

bool resolve_file_item(const std::string &path, FileItem *item)
{
	Dimensions dims;
	if (!probe_image_dimensions(path, &dims)) {
		/* Unknown or unusual headers: let libobs' image decoder decide. */
		gs_image_file_ex_t image{};
		gs_image_file_ex_init(&image, path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY_SRGB);
		const bool ok = image.loaded && image.cx > 0 && image.cy > 0;
		if (ok)
			dims = Dimensions{image.cx, image.cy};
		gs_image_file_ex_free(&image);
		if (!ok)
			return false;
	}
	if (dims.width == 0 || dims.height == 0 || dims.width > kMaxOutputDimension ||
	    dims.height > kMaxOutputDimension)
		return false;
	item->path = path;
	item->dims = dims;
	return true;
}

void expand_file_list(const std::vector<std::string> &entries, std::vector<FileItem> *out,
		      std::vector<std::string> *rejected)
{
	for (const std::string &entry : entries) {
		if (entry.empty())
			continue;

		os_dir_t *dir = os_opendir(entry.c_str());
		if (dir) {
			std::vector<std::string> names;
			for (;;) {
				struct os_dirent *dirent = os_readdir(dir);
				if (!dirent)
					break;
				if (dirent->directory)
					continue;
				/* Skip dotfiles, including macOS AppleDouble resource forks. */
				if (dirent->d_name[0] == '.')
					continue;
				if (!has_image_extension(dirent->d_name))
					continue;
				names.emplace_back(dirent->d_name);
			}
			os_closedir(dir);
			std::sort(names.begin(), names.end());

			for (const std::string &name : names) {
				const std::string path = join_path(entry, name.c_str());
				FileItem item;
				if (!os_file_exists(path.c_str()) || !resolve_file_item(path, &item)) {
					rejected->push_back(path);
					continue;
				}
				out->push_back(std::move(item));
			}
			continue;
		}

		FileItem item;
		if (!os_file_exists(entry.c_str()) || !resolve_file_item(entry, &item)) {
			rejected->push_back(entry);
			continue;
		}
		out->push_back(std::move(item));
	}
}

struct KenBurnsSource {
	obs_source_t *source = nullptr;

	mutable std::mutex mutex_;

	/* Shared configuration and playback state (guarded by mutex_). */
	Config cfg_;
	std::vector<FileItem> files_;
	Dimensions output_dims_;
	uint64_t generation_ = 0;
	Rng rng_{1};

	SlideState current_;
	SlideState previous_;
	bool transition_active_ = false;
	double transition_elapsed_ = 0.0;
	bool ending_active_ = false;
	double ending_elapsed_ = 0.0;
	bool finished_ = false;
	bool ended_hidden_ = false;
	bool stopped_ = false;
	bool manual_ = false;
	bool pause_on_deactivate_ = false;
	/* Alternating motion modes flip direction per slide; false is the first direction. */
	bool alternate_direction_ = false;
	enum obs_media_state state_ = OBS_MEDIA_STATE_NONE;

	std::vector<size_t> order_;
	size_t order_pos_ = 0;
	bool has_next_ = false;
	size_t next_index_ = 0;

	/* Read without the mutex by libobs. */
	std::atomic<uint32_t> out_width_{0};
	std::atomic<uint32_t> out_height_{0};

	Preloader preloader_;

	/* Graphics-thread-only resources (video_render, or destroy under graphics). */
	gs_effect_t *effect_ = nullptr;
	EffectParams params_;
	bool effect_failed_ = false;
	std::vector<CacheEntry> cache_;
	uint64_t render_frame_ = 0;

	/* ---- playback helpers (mutex_ must be held) ---- */

	void prepare_slide_locked(SlideState &slide, size_t index, double elapsed)
	{
		const FileItem &item = files_[index];
		slide = SlideState{};
		slide.active = true;
		slide.index = index;
		slide.path = item.path;
		slide.dims = item.dims;
		slide.elapsed = elapsed;
		slide.interval = slide_interval_seconds(cfg_);
		slide.duration = slide_duration_seconds(cfg_);
		if (cfg_.ken_burns) {
			slide.use_plan = true;
			slide.plan = make_motion_plan(cfg_.motion, cfg_.zoom_percent, item.dims,
						      output_dims_, cfg_.scale, cfg_.ease, rng_, nullptr,
						      alternate_direction_);
		}
	}

	void plan_next_locked()
	{
		has_next_ = false;
		const size_t count = files_.size();
		if (!current_.active || count == 0)
			return;

		if (!cfg_.loop) {
			if (order_pos_ + 1 < order_.size()) {
				has_next_ = true;
				next_index_ = order_[order_pos_ + 1];
			}
			return;
		}
		if (!cfg_.randomize) {
			has_next_ = true;
			next_index_ = (current_.index + 1) % count;
			return;
		}
		has_next_ = true;
		if (count <= 1) {
			next_index_ = current_.index;
		} else {
			size_t r = current_.index + 1 + rng_.next_below(count - 1);
			if (r >= count)
				r -= count;
			next_index_ = r;
		}
	}

	/* Rebuilds the play order and selects the first slide. Clears transition state. */
	void start_playback_locked()
	{
		previous_ = SlideState{};
		transition_active_ = false;
		transition_elapsed_ = 0.0;
		ending_active_ = false;
		ending_elapsed_ = 0.0;
		finished_ = false;
		ended_hidden_ = false;
		order_.clear();
		order_pos_ = 0;
		has_next_ = false;
		alternate_direction_ = false;

		const size_t count = files_.size();
		if (count == 0) {
			current_ = SlideState{};
			return;
		}

		size_t start = 0;
		if (!cfg_.loop) {
			order_.resize(count);
			for (size_t i = 0; i < count; ++i)
				order_[i] = i;
			if (cfg_.randomize) {
				for (size_t i = count; i > 1; --i) {
					const size_t j = rng_.next_below(i);
					std::swap(order_[i - 1], order_[j]);
				}
			}
			order_pos_ = 0;
			start = order_[0];
		} else if (cfg_.randomize) {
			start = rng_.next_below(count);
		}
		prepare_slide_locked(current_, start, 0.0);
		plan_next_locked();
	}

	void collect_preloads_locked(Events &events)
	{
		events.preload_generation = generation_;
		events.preload_paths.clear();
		if (!current_.active || ended_hidden_ || !has_next_ || next_index_ >= files_.size())
			return;
		/*
		 * Only preload the upcoming image. The current image is loaded
		 * synchronously by render when it is not already cached, so queueing it
		 * here would decode the same large file twice at startup and after edits.
		 */
		const std::string &next = files_[next_index_].path;
		if (next != current_.path)
			events.preload_paths.push_back(next);
	}

	void begin_slide_change_locked(size_t target, bool use_order, size_t new_order_pos,
				       double elapsed, Events &events)
	{
		SlideState old = current_;
		const bool had_old = old.active;

		previous_ = SlideState{};
		transition_active_ = false;
		transition_elapsed_ = 0.0;
		ending_active_ = false;
		ending_elapsed_ = 0.0;
		ended_hidden_ = false;
		finished_ = false;

		if (use_order)
			order_pos_ = new_order_pos;
		/* Every slide change flips direction, including Next/Previous and loops. */
		alternate_direction_ = !alternate_direction_;
		prepare_slide_locked(current_, target, elapsed);
		if (had_old && uses_transition(cfg_)) {
			previous_ = old;
			transition_active_ = true;
			transition_elapsed_ = 0.0;
		}
		plan_next_locked();

		events.slide_changed = true;
		events.index = target;
		events.path = current_.path;
		collect_preloads_locked(events);
	}

	void advance_animations_locked(double seconds)
	{
		if (transition_active_) {
			const double duration = transition_duration_seconds(cfg_);
			if (duration <= 0.0) {
				transition_active_ = false;
				transition_elapsed_ = 0.0;
				previous_.active = false;
			} else {
				transition_elapsed_ += seconds;
				if (transition_elapsed_ >= duration) {
					transition_elapsed_ = duration;
					transition_active_ = false;
					previous_.active = false;
				}
			}
		}

		if (ending_active_) {
			const double duration = transition_duration_seconds(cfg_);
			if (duration <= 0.0) {
				ending_active_ = false;
				ending_elapsed_ = 0.0;
				ended_hidden_ = true;
			} else {
				ending_elapsed_ += seconds;
				if (ending_elapsed_ >= duration) {
					ending_elapsed_ = duration;
					ending_active_ = false;
					ended_hidden_ = true;
				}
			}
		}
	}

	/* ---- events and preloading ---- */

	void enqueue_preloads(const Events &events)
	{
		for (const std::string &path : events.preload_paths)
			preloader_.enqueue(path, events.preload_generation);
	}

	void emit_slide_changed(size_t index, const std::string &path)
	{
		calldata_t cd = {};
		calldata_init(&cd);
		calldata_set_int(&cd, "index", static_cast<long long>(index));
		calldata_set_string(&cd, "path", path.c_str());
		signal_handler_t *handler = obs_source_get_signal_handler(source);
		signal_handler_signal(handler, "slide_changed", &cd);
		calldata_free(&cd);
	}

	void emit_events(const Events &events)
	{
		if (events.slide_changed)
			emit_slide_changed(events.index, events.path);
		if (events.ended)
			obs_source_media_ended(source);
	}

	/* ---- settings update ---- */

	void update_from_settings(obs_data_t *settings)
	{
		Config new_cfg = config_from_settings(settings);

		std::vector<std::string> entries;
		obs_data_array_t *array = obs_data_get_array(settings, S_FILES);
		if (array) {
			const size_t count = obs_data_array_count(array);
			entries.reserve(count);
			for (size_t i = 0; i < count; ++i) {
				obs_data_t *item = obs_data_array_item(array, i);
				const char *value = obs_data_get_string(item, "value");
				if (value && *value)
					entries.emplace_back(value);
				obs_data_release(item);
			}
			obs_data_array_release(array);
		}

		std::vector<FileItem> new_files;
		std::vector<std::string> rejected;
		expand_file_list(entries, &new_files, &rejected);
		for (const std::string &path : rejected)
			KB_LOG(LOG_WARNING, this, "Skipping unreadable or unsupported image '%s'", path.c_str());

		std::vector<Dimensions> sizes;
		sizes.reserve(new_files.size());
		for (const FileItem &item : new_files)
			sizes.push_back(item.dims);
		const Dimensions auto_size = max_dimensions(sizes);
		const Dimensions out_size = resolve_output_size(auto_size, new_cfg.custom_size);
		const size_t file_count = new_files.size();

		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			cfg_ = std::move(new_cfg);
			files_ = std::move(new_files);
			output_dims_ = out_size;
			out_width_.store(out_size.width, std::memory_order_relaxed);
			out_height_.store(out_size.height, std::memory_order_relaxed);
			++generation_;

			pause_on_deactivate_ = false;
			stopped_ = false;
			manual_ = (cfg_.slide_mode == SlideMode::Manual);
			start_playback_locked();
			if (files_.empty()) {
				state_ = OBS_MEDIA_STATE_NONE;
				has_next_ = false;
			} else {
				state_ = manual_ ? OBS_MEDIA_STATE_PAUSED : OBS_MEDIA_STATE_PLAYING;
				events.slide_changed = true;
				events.index = current_.index;
				events.path = current_.path;
				collect_preloads_locked(events);
			}
		}

		enqueue_preloads(events);
		emit_events(events);
		if (file_count > 0)
			obs_source_media_started(source);
		KB_LOG(LOG_INFO, this, "loaded %zu image(s), canvas %ux%u", file_count, out_size.width,
		       out_size.height);
	}

	/* ---- libobs callbacks ---- */

	void activate()
	{
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (cfg_.behavior == PlaybackBehavior::PauseUnpause) {
				pause_on_deactivate_ = false;
				if (!files_.empty() && current_.active && !stopped_ && !finished_)
					state_ = OBS_MEDIA_STATE_PLAYING;
				return;
			}
			if (cfg_.behavior != PlaybackBehavior::StopRestart || files_.empty())
				return;

			start_playback_locked();
			stopped_ = false;
			pause_on_deactivate_ = false;
			manual_ = (cfg_.slide_mode == SlideMode::Manual);
			state_ = manual_ ? OBS_MEDIA_STATE_PAUSED : OBS_MEDIA_STATE_PLAYING;
			events.slide_changed = true;
			events.index = current_.index;
			events.path = current_.path;
			collect_preloads_locked(events);
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	void deactivate()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (cfg_.behavior == PlaybackBehavior::PauseUnpause) {
			pause_on_deactivate_ = true;
			if (!files_.empty() && current_.active && !stopped_ && !finished_)
				state_ = OBS_MEDIA_STATE_PAUSED;
		}
	}

	void tick(float seconds)
	{
		if (!(seconds > 0.0f) || !std::isfinite(seconds))
			return;
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!current_.active)
				return;

			/* Transitions and fade-outs complete even while paused or stopped. */
			advance_animations_locked(seconds);

			bool advance_current = !manual_ && !pause_on_deactivate_ && !stopped_ &&
					       !finished_;
			if (transition_active_ || ending_active_)
				advance_current = true;
			/* Let the final slide finish its motion while it remains visible. */
			if (finished_ && !ended_hidden_ && !stopped_)
				advance_current = true;

			if (advance_current && !ended_hidden_) {
				current_.elapsed = std::min(current_.elapsed + seconds,
							   current_.duration);
			}
			if (transition_active_ && previous_.active) {
				previous_.elapsed = std::min(previous_.elapsed + seconds,
							     previous_.duration);
			}

			if (manual_ || pause_on_deactivate_ || stopped_ || finished_)
				return;

			if (current_.elapsed < current_.interval)
				return;

			if (!has_next_) {
				/* Start the ending transition at slide_time; motion continues through it. */
				if (cfg_.hide_when_done) {
					finished_ = true;
					state_ = OBS_MEDIA_STATE_ENDED;
					events.ended = true;
					transition_active_ = false;
					previous_.active = false;
					if (uses_transition(cfg_)) {
						ending_active_ = true;
						ending_elapsed_ = 0.0;
					} else {
						ending_active_ = false;
						ended_hidden_ = true;
					}
					return;
				}
				/* Holding the last slide: finish its motion, then report ended. */
				if (current_.elapsed >= current_.duration) {
					finished_ = true;
					current_.elapsed = current_.duration;
					state_ = OBS_MEDIA_STATE_ENDED;
					events.ended = true;
					ending_active_ = false;
				}
				return;
			}

			const double overshoot = current_.elapsed - current_.interval;
			const size_t target = next_index_;
			const bool use_order = !cfg_.loop;
			const size_t new_pos = order_pos_ + 1;
			begin_slide_change_locked(target, use_order, new_pos, overshoot, events);
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	void play_pause(bool pause)
	{
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (files_.empty())
				return;
			if (pause) {
				manual_ = true;
				state_ = OBS_MEDIA_STATE_PAUSED;
			} else if (stopped_ || finished_ || ended_hidden_ || !current_.active) {
				start_playback_locked();
				stopped_ = false;
				manual_ = false;
				state_ = OBS_MEDIA_STATE_PLAYING;
				events.slide_changed = true;
				events.index = current_.index;
				events.path = current_.path;
				collect_preloads_locked(events);
			} else {
				manual_ = false;
				state_ = OBS_MEDIA_STATE_PLAYING;
			}
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	void restart()
	{
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (files_.empty())
				return;
			start_playback_locked();
			stopped_ = false;
			manual_ = (cfg_.slide_mode == SlideMode::Manual);
			state_ = manual_ ? OBS_MEDIA_STATE_PAUSED : OBS_MEDIA_STATE_PLAYING;
			events.slide_changed = true;
			events.index = current_.index;
			events.path = current_.path;
			collect_preloads_locked(events);
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	void stop()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (files_.empty()) {
			stopped_ = true;
			state_ = OBS_MEDIA_STATE_STOPPED;
			return;
		}
		stopped_ = true;
		finished_ = true;
		state_ = OBS_MEDIA_STATE_STOPPED;
		transition_active_ = false;
		transition_elapsed_ = 0.0;
		previous_.active = false;
		if (!ended_hidden_ && current_.active) {
			if (uses_transition(cfg_)) {
				ending_active_ = true;
				ending_elapsed_ = 0.0;
			} else {
				ending_active_ = false;
				ending_elapsed_ = 0.0;
				ended_hidden_ = true;
			}
		}
	}

	void next_slide()
	{
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (files_.empty() || !current_.active || stopped_ || ended_hidden_ ||
			    transition_active_ || ending_active_)
				return;
			const size_t count = files_.size();
			if (count <= 1)
				return;

			size_t target = 0;
			size_t new_pos = order_pos_;
			bool use_order = false;
			bool found = false;
			if (!cfg_.loop) {
				if (order_pos_ + 1 < order_.size()) {
					new_pos = order_pos_ + 1;
					target = order_[new_pos];
					use_order = true;
					found = true;
				}
			} else if (!cfg_.randomize) {
				target = (current_.index + 1) % count;
				found = true;
			} else {
				if (has_next_ && next_index_ != current_.index) {
					target = next_index_;
				} else {
					target = current_.index + 1 + rng_.next_below(count - 1);
					if (target >= count)
						target -= count;
				}
				found = true;
			}
			if (!found)
				return;

			if (finished_) {
				finished_ = false;
				if (state_ == OBS_MEDIA_STATE_ENDED)
					state_ = manual_ ? OBS_MEDIA_STATE_PAUSED : OBS_MEDIA_STATE_PLAYING;
			}
			begin_slide_change_locked(target, use_order, new_pos, 0.0, events);
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	void previous_slide()
	{
		Events events;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (files_.empty() || !current_.active || stopped_ || ended_hidden_ ||
			    transition_active_ || ending_active_)
				return;
			const size_t count = files_.size();
			if (count <= 1)
				return;

			size_t target = 0;
			size_t new_pos = order_pos_;
			bool use_order = false;
			bool found = false;
			if (!cfg_.loop) {
				if (order_pos_ > 0) {
					new_pos = order_pos_ - 1;
					target = order_[new_pos];
					use_order = true;
					found = true;
				}
			} else if (!cfg_.randomize) {
				target = (current_.index + count - 1) % count;
				found = true;
			} else {
				target = current_.index + 1 + rng_.next_below(count - 1);
				if (target >= count)
					target -= count;
				found = true;
			}
			if (!found)
				return;

			if (finished_) {
				finished_ = false;
				if (state_ == OBS_MEDIA_STATE_ENDED)
					state_ = manual_ ? OBS_MEDIA_STATE_PAUSED : OBS_MEDIA_STATE_PLAYING;
			}
			begin_slide_change_locked(target, use_order, new_pos, 0.0, events);
		}
		enqueue_preloads(events);
		emit_events(events);
	}

	int64_t media_duration()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!current_.active || files_.empty())
			return 0;
		return static_cast<int64_t>(std::llround(current_.duration * 1000.0));
	}

	int64_t media_time()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!current_.active || files_.empty() || stopped_ || ended_hidden_)
			return 0;
		const double elapsed = std::clamp(current_.elapsed, 0.0, current_.duration);
		return static_cast<int64_t>(std::llround(elapsed * 1000.0));
	}

	enum obs_media_state state()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return state_;
	}

	/* ---- graphics-thread helpers (no mutex_ held) ---- */

	View evaluate_slide_locked(const SlideState &slide, const Dimensions &out) const
	{
		const double progress =
			slide.duration > 0.0 ? clamp01(slide.elapsed / slide.duration) : 1.0;
		if (!slide.use_plan)
			return static_view(slide.dims, out, cfg_.scale);
		return evaluate_motion(slide.plan, progress, slide.dims, out, cfg_.scale);
	}

	RenderSnapshot make_snapshot()
	{
		RenderSnapshot snapshot;
		std::lock_guard<std::mutex> lock(mutex_);
		snapshot.generation = generation_;
		snapshot.width = output_dims_.width;
		snapshot.height = output_dims_.height;
		if (files_.empty() || !current_.active || ended_hidden_ || snapshot.width == 0 ||
		    snapshot.height == 0)
			return snapshot;

		snapshot.show = true;
		snapshot.current_path = current_.path;
		snapshot.current_view = evaluate_slide_locked(current_, output_dims_);

		if (ending_active_) {
			const MotionKind motion = current_.use_plan ? current_.plan.kind
								   : MotionKind::ZoomIn;
			const Transition transition = effective_transition(cfg_.transition, motion);
			snapshot.state = 2;
			snapshot.transition = transition;
			snapshot.direction = transition_direction(transition, motion);
			const double duration = transition_duration_seconds(cfg_);
			snapshot.progress =
				duration > 0.0
					? eased_transition_progress(transition,
								    ending_elapsed_ / duration)
					: 1.0;
		} else if (transition_active_ && previous_.active) {
			const MotionKind motion = previous_.use_plan ? previous_.plan.kind
								    : MotionKind::ZoomIn;
			const Transition transition = effective_transition(cfg_.transition, motion);
			snapshot.state = 1;
			snapshot.transition = transition;
			snapshot.direction = transition_direction(transition, motion);
			snapshot.has_previous = true;
			snapshot.previous_path = previous_.path;
			snapshot.previous_view = evaluate_slide_locked(previous_, output_dims_);
			const double duration = transition_duration_seconds(cfg_);
			snapshot.progress =
				duration > 0.0
					? eased_transition_progress(transition,
								    transition_elapsed_ / duration)
					: 1.0;
		}
		return snapshot;
	}

	void free_cache_entry(CacheEntry &entry)
	{
		if (entry.image.loaded) {
			gs_image_file_ex_free(&entry.image);
			entry.image = gs_image_file_ex_t{};
		}
		if (!entry.failed)
			preloader_.forget(entry.generation, entry.path);
	}

	void clear_cache()
	{
		for (CacheEntry &entry : cache_)
			free_cache_entry(entry);
		cache_.clear();
	}

	void destroy_effect()
	{
		if (effect_) {
			gs_effect_destroy(effect_);
			effect_ = nullptr;
		}
		params_ = EffectParams{};
	}

	CacheEntry *find_cache(uint64_t generation, const std::string &path)
	{
		for (CacheEntry &entry : cache_) {
			if (entry.generation == generation && entry.path == path)
				return &entry;
		}
		return nullptr;
	}

	void add_cache_entry(CacheEntry &&entry)
	{
		cache_.push_back(std::move(entry));
	}

	/* Removes stale generations and enforces the cache budget without evicting pins. */
	void prune_cache(uint64_t generation, const std::string &pin_a, const std::string &pin_b)
	{
		for (auto it = cache_.begin(); it != cache_.end();) {
			if (it->generation != generation) {
				free_cache_entry(*it);
				it = cache_.erase(it);
				continue;
			}
			++it;
		}

		auto is_pinned = [&](const CacheEntry &entry) {
			return entry.path == pin_a || (!pin_b.empty() && entry.path == pin_b);
		};

		for (;;) {
			uint64_t total = 0;
			for (const CacheEntry &entry : cache_)
				total += entry.bytes;
			if (cache_.size() <= kMaxCacheEntries && total <= kMaxCacheBytes)
				break;

			auto victim = cache_.end();
			for (auto it = cache_.begin(); it != cache_.end(); ++it) {
				if (is_pinned(*it))
					continue;
				if (victim == cache_.end() || it->last_used < victim->last_used)
					victim = it;
			}
			if (victim == cache_.end())
				break;
			free_cache_entry(*victim);
			cache_.erase(victim);
		}
	}

	void sync_preloads(uint64_t generation)
	{
		std::vector<std::shared_ptr<PreloadJob>> finished = preloader_.take_finished(generation);
		for (const std::shared_ptr<PreloadJob> &job : finished) {
			const int status = job->status.load(std::memory_order_acquire);
			if (status != 1 || !job->image.loaded) {
				preloader_.forget(generation, job->path);
				CacheEntry failed;
				failed.path = job->path;
				failed.generation = generation;
				failed.failed = true;
				failed.last_used = render_frame_;
				if (!find_cache(generation, job->path)) {
					KB_LOG(LOG_WARNING, this, "failed to decode image '%s'",
					       job->path.c_str());
					add_cache_entry(std::move(failed));
				}
				continue;
			}
			if (find_cache(generation, job->path)) {
				/* A synchronous load or duplicate job already supplied it. */
				preloader_.forget(generation, job->path);
				continue;
			}
			gs_image_file_ex_init_texture(&job->image);
			if (!job->image.loaded || !job->image.texture) {
				if (job->image.loaded)
					gs_image_file_ex_free(&job->image);
				job->image = gs_image_file_ex_t{};
				preloader_.forget(generation, job->path);
				CacheEntry failed;
				failed.path = job->path;
				failed.generation = generation;
				failed.failed = true;
				failed.last_used = render_frame_;
				KB_LOG(LOG_WARNING, this, "failed to create texture for image '%s'",
				       job->path.c_str());
				add_cache_entry(std::move(failed));
				continue;
			}

			CacheEntry entry;
			entry.path = job->path;
			entry.generation = generation;
			entry.image = job->image;
			job->image = gs_image_file_ex_t{};
			entry.last_used = render_frame_;
			entry.last_gif_time_ns = obs_get_video_frame_time();
			entry.bytes = static_cast<uint64_t>(entry.image.cx) * entry.image.cy * 4ULL +
				      entry.image.mem_usage;
			add_cache_entry(std::move(entry));
		}
	}

	/* Synchronous fallback if an image was not preloaded in time. */
	CacheEntry *ensure_image(uint64_t generation, const std::string &path)
	{
		CacheEntry *existing = find_cache(generation, path);
		if (existing) {
			existing->last_used = render_frame_;
			return (existing->failed || !existing->image.texture) ? nullptr : existing;
		}

		CacheEntry entry;
		entry.path = path;
		entry.generation = generation;
		entry.last_used = render_frame_;

		gs_image_file_ex_init(&entry.image, path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY_SRGB);
		if (!entry.image.loaded) {
			entry.failed = true;
			entry.image = gs_image_file_ex_t{};
			KB_LOG(LOG_WARNING, this, "failed to decode image '%s'", path.c_str());
			add_cache_entry(std::move(entry));
			return nullptr;
		}
		gs_image_file_ex_init_texture(&entry.image);
		if (!entry.image.loaded || !entry.image.texture) {
			if (entry.image.loaded)
				gs_image_file_ex_free(&entry.image);
			entry.image = gs_image_file_ex_t{};
			entry.failed = true;
			KB_LOG(LOG_WARNING, this, "failed to create texture for image '%s'", path.c_str());
			add_cache_entry(std::move(entry));
			return nullptr;
		}
		entry.last_gif_time_ns = obs_get_video_frame_time();
		entry.bytes = static_cast<uint64_t>(entry.image.cx) * entry.image.cy * 4ULL +
			      entry.image.mem_usage;
		add_cache_entry(std::move(entry));

		/* The vector may have reallocated; look the entry up again. */
		CacheEntry *stored = find_cache(generation, path);
		return stored && stored->image.texture ? stored : nullptr;
	}

	bool ensure_effect()
	{
		if (effect_)
			return true;
		if (effect_failed_)
			return false;
		char *error = nullptr;
		effect_ = gs_effect_create(kKenBurnsEffect, "ken-burns.effect", &error);
		if (!effect_) {
			KB_LOG(LOG_ERROR, this, "failed to create Ken Burns effect: %s",
			       error ? error : "unknown error");
			if (error)
				bfree(error);
			effect_failed_ = true;
			return false;
		}
		params_.tex_a = gs_effect_get_param_by_name(effect_, "tex_a");
		params_.tex_b = gs_effect_get_param_by_name(effect_, "tex_b");
		params_.center_a = gs_effect_get_param_by_name(effect_, "center_a");
		params_.size_a = gs_effect_get_param_by_name(effect_, "size_a");
		params_.center_b = gs_effect_get_param_by_name(effect_, "center_b");
		params_.size_b = gs_effect_get_param_by_name(effect_, "size_b");
		params_.slide_dir = gs_effect_get_param_by_name(effect_, "slide_dir");
		params_.progress = gs_effect_get_param_by_name(effect_, "progress");
		params_.transition_type = gs_effect_get_param_by_name(effect_, "transition_type");
		params_.state = gs_effect_get_param_by_name(effect_, "state");
		if (!params_.tex_a || !params_.tex_b || !params_.center_a || !params_.size_a ||
		    !params_.center_b || !params_.size_b || !params_.slide_dir ||
		    !params_.progress || !params_.transition_type || !params_.state) {
			blog(LOG_ERROR, "[obs-ken-burns-slideshow: '%s'] Ken Burns effect is missing expected parameters",
			     obs_source_get_name(source));
			destroy_effect();
			effect_failed_ = true;
			return false;
		}
		return true;
	}

	void tick_gif(CacheEntry *entry)
	{
		if (!entry || !entry->image.loaded || !entry->image.is_animated_gif)
			return;
		const uint64_t now = obs_get_video_frame_time();
		if (entry->last_gif_time_ns == 0) {
			entry->last_gif_time_ns = now;
			return;
		}
		if (now <= entry->last_gif_time_ns)
			return;
		uint64_t elapsed = now - entry->last_gif_time_ns;
		if (elapsed > 1000000000ULL)
			elapsed = 1000000000ULL;
		entry->last_gif_time_ns = now;
		if (gs_image_file_ex_tick(&entry->image, elapsed))
			gs_image_file_ex_update_texture(&entry->image);
	}

	void render()
	{
		++render_frame_;
		const RenderSnapshot snapshot = make_snapshot();
		sync_preloads(snapshot.generation);
		if (!snapshot.show || snapshot.width == 0 || snapshot.height == 0) {
			/* Drop stale-generation textures even while nothing is visible. */
			prune_cache(snapshot.generation, std::string(), std::string());
			return;
		}
		if (!ensure_effect())
			return;

		int state = snapshot.state;
		View current_view = snapshot.current_view;
		View previous_view = snapshot.previous_view;
		std::string current_path = snapshot.current_path;
		std::string previous_path;
		const bool want_previous = state == 1 && snapshot.has_previous;

		/* ensure_image() may reallocate cache_: only test these pointers for null. */
		CacheEntry *current_entry = ensure_image(snapshot.generation, current_path);
		CacheEntry *previous_entry =
			want_previous ? ensure_image(snapshot.generation, snapshot.previous_path)
				      : nullptr;

		/* Graceful degradation when one side of a transition is unavailable. */
		if (state == 1) {
			if (!current_entry && previous_entry) {
				current_path = snapshot.previous_path;
				current_view = previous_view;
				state = 0;
			} else if (!current_entry) {
				return;
			} else if (!previous_entry) {
				state = 0;
			} else {
				previous_path = snapshot.previous_path;
			}
		} else if (!current_entry) {
			return;
		}

		prune_cache(snapshot.generation, current_path, previous_path);

		/* Re-fetch after possible reallocation/eviction. */
		current_entry = find_cache(snapshot.generation, current_path);
		if (!current_entry || !current_entry->image.texture)
			return;
		gs_texture_t *tex_b = current_entry->image.texture;
		gs_texture_t *tex_a = tex_b;
		previous_entry = state == 1 ? find_cache(snapshot.generation, previous_path) : nullptr;
		if (state == 1) {
			if (previous_entry && previous_entry->image.texture)
				tex_a = previous_entry->image.texture;
			else
				state = 0;
		}
		tick_gif(current_entry);
		if (state == 1)
			tick_gif(previous_entry);

		vec2 center_a;
		vec2 size_a;
		vec2 center_b;
		vec2 size_b;
		vec2 dir;
		vec2_set(&center_a, static_cast<float>(previous_view.center_u),
			 static_cast<float>(previous_view.center_v));
		vec2_set(&size_a, static_cast<float>(previous_view.size_u),
			 static_cast<float>(previous_view.size_v));
		vec2_set(&center_b, static_cast<float>(current_view.center_u),
			 static_cast<float>(current_view.center_v));
		vec2_set(&size_b, static_cast<float>(current_view.size_u),
			 static_cast<float>(current_view.size_v));
		switch (snapshot.direction) {
		case Direction::Right:
			vec2_set(&dir, -1.0f, 0.0f);
			break;
		case Direction::Up:
			vec2_set(&dir, 0.0f, 1.0f);
			break;
		case Direction::Down:
			vec2_set(&dir, 0.0f, -1.0f);
			break;
		case Direction::Left:
		default:
			vec2_set(&dir, 1.0f, 0.0f);
			break;
		}

		gs_effect_set_texture_srgb(params_.tex_a, tex_a);
		gs_effect_set_texture_srgb(params_.tex_b, tex_b);
		gs_effect_set_vec2(params_.center_a, &center_a);
		gs_effect_set_vec2(params_.size_a, &size_a);
		gs_effect_set_vec2(params_.center_b, &center_b);
		gs_effect_set_vec2(params_.size_b, &size_b);
		gs_effect_set_vec2(params_.slide_dir, &dir);
		gs_effect_set_float(params_.progress, static_cast<float>(clamp01(snapshot.progress)));
		gs_effect_set_float(params_.transition_type, transition_type_code(snapshot.transition));
		gs_effect_set_float(params_.state, static_cast<float>(state));

		const bool previous_srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(effect_, "Draw"))
			gs_draw_sprite(nullptr, 0, snapshot.width, snapshot.height);
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(previous_srgb);
	}

	void destroy_resources()
	{
		preloader_.shutdown();
		obs_enter_graphics();
		destroy_effect();
		clear_cache();
		obs_leave_graphics();
	}
};

/* ---- libobs callback glue ---- */

const char *kb_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return KB_TEXT("SourceName");
}

void *kb_create(obs_data_t *settings, obs_source_t *source)
{
	auto *self = new KenBurnsSource();
	self->source = source;

	const uint64_t now = static_cast<uint64_t>(
		std::chrono::high_resolution_clock::now().time_since_epoch().count());
	const uint64_t seed = now ^ reinterpret_cast<uintptr_t>(self) ^
			      (static_cast<uint64_t>(obs_get_video_frame_time()) << 17);
	self->rng_ = Rng(seed);

	proc_handler_t *ph = obs_source_get_proc_handler(source);
	proc_handler_add(ph, "void current_index(out int current_index)", [](void *data, calldata_t *cd) {
		auto *self = static_cast<KenBurnsSource *>(data);
		long long index = 0;
		{
			std::lock_guard<std::mutex> lock(self->mutex_);
			index = self->current_.active ? static_cast<long long>(self->current_.index) : 0;
		}
		calldata_set_int(cd, "current_index", index);
	}, self);
	proc_handler_add(ph, "void total_files(out int total_files)", [](void *data, calldata_t *cd) {
		auto *self = static_cast<KenBurnsSource *>(data);
		long long total = 0;
		{
			std::lock_guard<std::mutex> lock(self->mutex_);
			total = static_cast<long long>(self->files_.size());
		}
		calldata_set_int(cd, "total_files", total);
	}, self);

	signal_handler_t *sh = obs_source_get_signal_handler(source);
	signal_handler_add(sh, "void slide_changed(int index, string path)");

	auto register_hotkey = [&](const char *name, const char *description, obs_hotkey_func callback) {
		return obs_hotkey_register_source(source, name, description, callback, self);
	};
	register_hotkey("KenBurns.PlayPause", KB_TEXT("Hotkey.PlayPause"), [](void *data, obs_hotkey_id,
									   obs_hotkey_t *, bool pressed) {
		if (!pressed)
			return;
		auto *self = static_cast<KenBurnsSource *>(data);
		if (!obs_source_showing(self->source))
			return;
		bool pause = false;
		{
			std::lock_guard<std::mutex> lock(self->mutex_);
			pause = self->state_ == OBS_MEDIA_STATE_PLAYING && !self->manual_;
		}
		self->play_pause(pause);
	});
	register_hotkey("KenBurns.Restart", KB_TEXT("Hotkey.Restart"),
			[](void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (!pressed)
					return;
				auto *self = static_cast<KenBurnsSource *>(data);
				if (obs_source_showing(self->source))
					self->restart();
			});
	register_hotkey("KenBurns.Stop", KB_TEXT("Hotkey.Stop"),
			[](void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (!pressed)
					return;
				auto *self = static_cast<KenBurnsSource *>(data);
				if (obs_source_showing(self->source))
					self->stop();
			});
	register_hotkey("KenBurns.NextSlide", KB_TEXT("Hotkey.NextSlide"),
			[](void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (!pressed)
					return;
				auto *self = static_cast<KenBurnsSource *>(data);
				if (!obs_source_showing(self->source))
					return;
				bool manual = false;
				{
					std::lock_guard<std::mutex> lock(self->mutex_);
					manual = self->manual_;
				}
				if (manual)
					self->next_slide();
			});
	register_hotkey("KenBurns.PreviousSlide", KB_TEXT("Hotkey.PreviousSlide"),
			[](void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (!pressed)
					return;
				auto *self = static_cast<KenBurnsSource *>(data);
				if (!obs_source_showing(self->source))
					return;
				bool manual = false;
				{
					std::lock_guard<std::mutex> lock(self->mutex_);
					manual = self->manual_;
				}
				if (manual)
					self->previous_slide();
			});

	self->update_from_settings(settings);
	return self;
}

void kb_destroy(void *data)
{
	auto *self = static_cast<KenBurnsSource *>(data);
	self->destroy_resources();
	delete self;
}

void kb_update(void *data, obs_data_t *settings)
{
	static_cast<KenBurnsSource *>(data)->update_from_settings(settings);
}

void kb_activate(void *data)
{
	static_cast<KenBurnsSource *>(data)->activate();
}

void kb_deactivate(void *data)
{
	static_cast<KenBurnsSource *>(data)->deactivate();
}

void kb_video_tick(void *data, float seconds)
{
	static_cast<KenBurnsSource *>(data)->tick(seconds);
}

void kb_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	static_cast<KenBurnsSource *>(data)->render();
}

uint32_t kb_get_width(void *data)
{
	return static_cast<KenBurnsSource *>(data)->out_width_.load(std::memory_order_relaxed);
}

uint32_t kb_get_height(void *data)
{
	return static_cast<KenBurnsSource *>(data)->out_height_.load(std::memory_order_relaxed);
}

void kb_play_pause(void *data, bool pause)
{
	static_cast<KenBurnsSource *>(data)->play_pause(pause);
}

void kb_restart(void *data)
{
	static_cast<KenBurnsSource *>(data)->restart();
}

void kb_stop(void *data)
{
	static_cast<KenBurnsSource *>(data)->stop();
}

void kb_next(void *data)
{
	static_cast<KenBurnsSource *>(data)->next_slide();
}

void kb_previous(void *data)
{
	static_cast<KenBurnsSource *>(data)->previous_slide();
}

int64_t kb_get_duration(void *data)
{
	return static_cast<KenBurnsSource *>(data)->media_duration();
}

int64_t kb_get_time(void *data)
{
	return static_cast<KenBurnsSource *>(data)->media_time();
}

enum obs_media_state kb_get_state(void *data)
{
	return static_cast<KenBurnsSource *>(data)->state();
}

enum gs_color_space kb_get_color_space(void *data, size_t count,
				       const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	return GS_CS_SRGB;
}

/* ---- properties ---- */

bool kb_enabled_modified(obs_properties_t *props, obs_property_t *property, obs_data_t *settings)
{
	UNUSED_PARAMETER(property);
	const bool enabled = obs_data_get_bool(settings, S_KB_ENABLED);
	const char *names[] = {S_KB_ZOOM, S_KB_MOTION, S_KB_EASE};
	for (const char *name : names) {
		obs_property_t *p = obs_properties_get(props, name);
		if (p)
			obs_property_set_enabled(p, enabled);
	}
	/* Enabled state is part of the layout; ask the UI to rebuild the controls. */
	return true;
}

obs_properties_t *kb_properties(void *data)
{
	auto *self = static_cast<KenBurnsSource *>(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = nullptr;

	/* Ken Burns group. */
	obs_properties_t *kb_group = obs_properties_create();
	p = obs_properties_add_float_slider(kb_group, S_KB_ZOOM, KB_TEXT("Zoom"), kMinZoomPercent,
					    kMaxZoomPercent, 1.0);
	obs_property_float_set_suffix(p, " %");
	obs_property_set_long_description(p, KB_TEXT("Zoom.Description"));

	p = obs_properties_add_list(kb_group, S_KB_MOTION, KB_TEXT("Motion"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("Motion.Random"), motion_id(Motion::Random));
	obs_property_list_add_string(p, KB_TEXT("Motion.ZoomIn"), motion_id(Motion::ZoomIn));
	obs_property_list_add_string(p, KB_TEXT("Motion.ZoomOut"), motion_id(Motion::ZoomOut));
	obs_property_list_add_string(p, KB_TEXT("Motion.ZoomRandomDirection"),
				     motion_id(Motion::ZoomRandomDirection));
	obs_property_list_add_string(p, KB_TEXT("Motion.ZoomAlternatingDirection"),
				     motion_id(Motion::ZoomAlternatingDirection));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanLeftToRight"),
				     motion_id(Motion::PanLeftToRight));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanRightToLeft"),
				     motion_id(Motion::PanRightToLeft));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanHorizontalRandomDirection"),
				     motion_id(Motion::PanHorizontalRandomDirection));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanHorizontalAlternatingDirection"),
				     motion_id(Motion::PanHorizontalAlternatingDirection));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanTopToBottom"),
				     motion_id(Motion::PanTopToBottom));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanBottomToTop"),
				     motion_id(Motion::PanBottomToTop));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanVerticalRandomDirection"),
				     motion_id(Motion::PanVerticalRandomDirection));
	obs_property_list_add_string(p, KB_TEXT("Motion.PanVerticalAlternatingDirection"),
				     motion_id(Motion::PanVerticalAlternatingDirection));
	obs_property_set_long_description(p, KB_TEXT("Motion.Description"));

	p = obs_properties_add_bool(kb_group, S_KB_EASE, KB_TEXT("Ease"));
	obs_property_set_long_description(p, KB_TEXT("Ease.Description"));

	p = obs_properties_add_list(kb_group, S_KB_SCALE, KB_TEXT("Scale"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("Scale.Fill"), scale_mode_id(ScaleMode::Fill));
	obs_property_list_add_string(p, KB_TEXT("Scale.Fit"), scale_mode_id(ScaleMode::Fit));
	obs_property_set_long_description(p, KB_TEXT("Scale.Description"));

	p = obs_properties_add_bool(props, S_KB_ENABLED, KB_TEXT("Enable"));
	obs_property_set_modified_callback(p, kb_enabled_modified);
	obs_properties_add_group(props, "kb_group", KB_TEXT("Group.KenBurns"), OBS_GROUP_NORMAL,
				 kb_group);

	/* Playback group. */
	obs_properties_t *playback = obs_properties_create();
	p = obs_properties_add_list(playback, S_BEHAVIOR, KB_TEXT("Behavior"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("Behavior.AlwaysPlay"),
				     behavior_id(PlaybackBehavior::AlwaysPlay));
	obs_property_list_add_string(p, KB_TEXT("Behavior.StopRestart"),
				     behavior_id(PlaybackBehavior::StopRestart));
	obs_property_list_add_string(p, KB_TEXT("Behavior.PauseUnpause"),
				     behavior_id(PlaybackBehavior::PauseUnpause));

	p = obs_properties_add_list(playback, S_MODE, KB_TEXT("SlideMode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("SlideMode.Auto"), slide_mode_id(SlideMode::Auto));
	obs_property_list_add_string(p, KB_TEXT("SlideMode.Manual"),
				     slide_mode_id(SlideMode::Manual));

	p = obs_properties_add_list(playback, S_TRANSITION, KB_TEXT("Transition"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("Transition.Cut"), transition_id(Transition::Cut));
	obs_property_list_add_string(p, KB_TEXT("Transition.Fade"), transition_id(Transition::Fade));
	obs_property_list_add_string(p, KB_TEXT("Transition.Swipe"),
				     transition_id(Transition::Swipe));
	obs_property_list_add_string(p, KB_TEXT("Transition.Slide"),
				     transition_id(Transition::Slide));
	obs_property_list_add_string(p, KB_TEXT("Transition.SlideOpposite"),
				     transition_id(Transition::SlideOpposite));
	obs_property_list_add_string(p, KB_TEXT("Transition.SwipeOpposite"),
				     transition_id(Transition::SwipeOpposite));
	obs_property_list_add_string(p, KB_TEXT("Transition.SlideAdaptive"),
				     transition_id(Transition::SlideAdaptive));
	obs_property_list_add_string(p, KB_TEXT("Transition.SwipeAdaptive"),
				     transition_id(Transition::SwipeAdaptive));

	p = obs_properties_add_int(playback, S_SLIDE_TIME, KB_TEXT("SlideTime"), kMinSlideTimeMs,
				   kMaxSlideTimeMs, 50);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, KB_TEXT("SlideTime.Description"));

	p = obs_properties_add_int(playback, S_TR_SPEED, KB_TEXT("TransitionSpeed"),
				   kMinTransitionSpeedMs, kMaxTransitionSpeedMs, 50);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, KB_TEXT("TransitionSpeed.Description"));

	obs_properties_add_bool(playback, S_LOOP, KB_TEXT("Loop"));
	obs_properties_add_bool(playback, S_HIDE, KB_TEXT("HideWhenDone"));
	p = obs_properties_add_bool(playback, S_RANDOMIZE, KB_TEXT("Randomize"));
	obs_property_set_long_description(p, KB_TEXT("Randomize.Description"));
	obs_properties_add_group(props, "playback_group", KB_TEXT("Group.Playback"), OBS_GROUP_NORMAL,
				 playback);

	/* Output group. */
	obs_properties_t *output = obs_properties_create();
	p = obs_properties_add_list(output, S_CUSTOM_SIZE, KB_TEXT("CustomSize"),
				    OBS_COMBO_TYPE_EDITABLE, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, KB_TEXT("CustomSize.Auto"), "Auto");
	static const char *aspects[] = {"16:9", "16:10", "4:3", "1:1"};
	for (const char *aspect : aspects)
		obs_property_list_add_string(p, aspect, aspect);
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.base_width > 0 && ovi.base_height > 0) {
		char text[64];
		snprintf(text, sizeof(text), "%ux%u", ovi.base_width, ovi.base_height);
		obs_property_list_add_string(p, text, text);
	}
	obs_property_set_long_description(p, KB_TEXT("CustomSize.Description"));
	obs_properties_add_group(props, "output_group", KB_TEXT("Group.Output"), OBS_GROUP_NORMAL,
				 output);

	/*
	 * The editable list is added last: OBS gives it most of the dialog height,
	 * so placing it first would push every other control below the scroll fold.
	 */
	std::string default_path;
	if (self) {
		std::lock_guard<std::mutex> lock(self->mutex_);
		if (!self->files_.empty()) {
			default_path = self->files_.back().path;
			std::replace(default_path.begin(), default_path.end(), '\\', '/');
			const size_t slash = default_path.find_last_of('/');
			if (slash != std::string::npos)
				default_path.resize(slash + 1);
			else
				default_path.clear();
		}
	}
	p = obs_properties_add_editable_list(props, S_FILES, KB_TEXT("Files"),
					     OBS_EDITABLE_LIST_TYPE_FILES,
					     image_file_dialog_filter(), default_path.c_str());
	obs_property_set_long_description(p, KB_TEXT("Files.Description"));

	return props;
}

void kb_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, S_TRANSITION, "fade");
	obs_data_set_default_int(settings, S_SLIDE_TIME, 8000);
	obs_data_set_default_int(settings, S_TR_SPEED, 1000);
	obs_data_set_default_string(settings, S_CUSTOM_SIZE, "Auto");
	obs_data_set_default_string(settings, S_BEHAVIOR, behavior_id(PlaybackBehavior::AlwaysPlay));
	obs_data_set_default_string(settings, S_MODE, slide_mode_id(SlideMode::Auto));
	obs_data_set_default_bool(settings, S_LOOP, true);
	obs_data_set_default_bool(settings, S_HIDE, false);
	obs_data_set_default_bool(settings, S_RANDOMIZE, false);
	obs_data_set_default_bool(settings, S_KB_ENABLED, true);
	obs_data_set_default_double(settings, S_KB_ZOOM, kDefaultZoomPercent);
	obs_data_set_default_string(settings, S_KB_MOTION, motion_id(Motion::Random));
	obs_data_set_default_bool(settings, S_KB_EASE, true);
	obs_data_set_default_string(settings, S_KB_SCALE, scale_mode_id(ScaleMode::Fill));
}

/* ---- missing files ---- */

void kb_missing_file_callback(void *src, const char *new_path, void *data)
{
	auto *self = static_cast<KenBurnsSource *>(src);
	const char *orig_path = static_cast<const char *>(data);
	if (!orig_path)
		return;
	if (!self) {
		bfree(data);
		return;
	}

	obs_data_t *settings = obs_source_get_settings(self->source);
	obs_data_array_t *files = obs_data_get_array(settings, S_FILES);
	const size_t count = files ? obs_data_array_count(files) : 0;
	for (size_t i = 0; i < count; ++i) {
		obs_data_t *file = obs_data_array_item(files, i);
		const char *path = obs_data_get_string(file, "value");
		if (path && strcmp(path, orig_path) == 0) {
			if (new_path && *new_path)
				obs_data_set_string(file, "value", new_path);
			else
				obs_data_array_erase(files, i);
			obs_data_release(file);
			break;
		}
		obs_data_release(file);
	}
	if (files)
		obs_data_array_release(files);

	obs_source_update(self->source, settings);
	obs_data_release(settings);
	bfree(data);
}

obs_missing_files_t *kb_missing_files(void *data)
{
	auto *self = static_cast<KenBurnsSource *>(data);
	obs_missing_files_t *missing = obs_missing_files_create();
	obs_data_t *settings = obs_source_get_settings(self->source);
	obs_data_array_t *files = obs_data_get_array(settings, S_FILES);
	const size_t count = files ? obs_data_array_count(files) : 0;
	for (size_t i = 0; i < count; ++i) {
		obs_data_t *item = obs_data_array_item(files, i);
		const char *path = obs_data_get_string(item, "value");
		if (path && *path && !os_file_exists(path)) {
			char *copy = bstrdup(path);
			obs_missing_file_t *file = obs_missing_file_create(
				path, kb_missing_file_callback, OBS_MISSING_FILE_SOURCE, self->source,
				copy);
			obs_missing_files_add_file(missing, file);
		}
		obs_data_release(item);
	}
	if (files)
		obs_data_array_release(files);
	obs_data_release(settings);
	return missing;
}

obs_source_info make_source_info()
{
	obs_source_info info = {};
	info.id = "ken_burns_slideshow";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			    OBS_SOURCE_CONTROLLABLE_MEDIA;
	info.get_name = kb_get_name;
	info.create = kb_create;
	info.destroy = kb_destroy;
	info.update = kb_update;
	info.activate = kb_activate;
	info.deactivate = kb_deactivate;
	info.video_tick = kb_video_tick;
	info.video_render = kb_video_render;
	info.get_width = kb_get_width;
	info.get_height = kb_get_height;
	info.get_defaults = kb_defaults;
	info.get_properties = kb_properties;
	info.missing_files = kb_missing_files;
	info.icon_type = OBS_ICON_TYPE_SLIDESHOW;
	info.media_play_pause = kb_play_pause;
	info.media_restart = kb_restart;
	info.media_stop = kb_stop;
	info.media_next = kb_next;
	info.media_previous = kb_previous;
	info.media_get_duration = kb_get_duration;
	info.media_get_time = kb_get_time;
	info.media_get_state = kb_get_state;
	info.video_get_color_space = kb_get_color_space;
	return info;
}

} // namespace

obs_source_info ken_burns_source_info = make_source_info();
