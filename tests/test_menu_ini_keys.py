"""The saved settings' keys (#1633, step 1; #2434 f): each a key of settings.toml, under its mod's table (the lines of
longshot_options.ini and settings.ini before, which the game reads once into it by the same keys). Every saved setting's
key is its declaration's id (game/mods/<mod>/mod.toml), and the keys players' files hold stay as they are.

A key was made from the row's label, so renaming a row moved its setting to a new line and the player's value was lost (and a
control bridge script asking for the old name got nothing). Now each setting's key is its id, whatever its label. This check
fails when one of FROZEN's keys is no mod's saved setting (gone or renamed), when a saved key is new (add it to FROZEN on
purpose), when two mods declare one key, and when a key moved to another owner: FROZEN holds each key with the value its
row saved, a renderer row's ("&opts.x", an area mod's setting since the cutover; "&env:<switch>", a renderer switch an area
mod's hidden setting replaced) or a system mod's ("game:<owner>", the mod's folder upper-cased, and MOVED for a row that
moved into one), so two keys swapped fail too. A key nothing reads since the clean break (RETIRED: Discord's
discord_status) still counts, so no setting takes it again. No game, no compiler.

    python -I -B tests/test_menu_ini_keys.py
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# (the keys of 2026-11-18, main c507b98c, as players' files hold them: odd ones included, "autosave:" and "amd_anti-lag_2")
FROZEN = {   # (a key: the value its row saves, as players' files hold them)
    "amd_anti-lag_2": "&opts.antilag",
    "anisotropic_filtering": "&opts.anisotropy",
    "area_name_banner": "game:AREA_NAMES",   # (new with the area names system mod's banner)
    "astc_as_rgba8": "&opts.astc_rgba8",
    "audio_output": "&opts.audio_output",
    "autosave:": "&opts.transition_autosave",
    "button_prompts": "&opts.prompts",
    "camera_speed": "&opts.camera_speed",
    "colour_vision": "&opts.colour_vision",
    "command_palette_key": "&opts.palette_key",   # (new with the command palette's key, 2026-11-24)
    "compact_menu": "&opts.compact_menu",   # (new with the compact menu's row, 2026-12-02)
    "compact_menu_key": "&opts.compact_menu_key",
    "controller_in_background": "&opts.pad_background",
    "controller_menu_button": "&opts.pad_menu",
    "cpu_and_gpu_lines": "&opts.fps_dev_show[11]",
    "render_lines": "&opts.fps_dev_show[12]",
    "crt_filter": "&opts.crt_filter",
    "crt_lines": "&opts.crt_lines",
    "damage_taken": "&opts.damage_taken",
    "debug_tools": "&opts.debug_tools",
    "drift_correction": "&opts.input_replay_sync",
    "descriptor_reuse": "&opts.descriptor_reuse",
    "keyboard": "&opts.keyboard",   # (issue #1563: the Controls Keyboard row, Auto/On/Off)
    "disable_camera_centering": "&opts.disable_camera_centering",
    "discord_status": "&opts.discord",
    "dispatches_line": "&opts.fps_dev_show[3]",
    "dlss": "&opts.dlss",
    "dlss5": "&opts.dlss5",
    "dlss5_preset": "&preset_ui",   # (main's DLSS 5 preset row: its setting, saved since #2434)
    "dlss5_custom": "&opts.dlss5_custom",   # (main's dlss5_custom= line: the player's Custom set, the graphics mod's hidden setting)
    # (main's own lines of the renderer, hidden settings of the graphics mod since area 2: Auto (this PC)'s and the budget)
    "memory_budget": "&opts.budget",
    "auto_for": "&auto_for",
    "auto_tuned": "&auto_tuned",
    "auto_steps": "&auto_tuning.steps",
    "dlss5_resolution": "&opts.dlss5_resolution",
    "dlss5_detail": "&opts.dlss5_detail",
    "dlss5_colour": "&opts.dlss5_colour",
    "dlss5_style": "&opts.dlss5_style",
    "dlss5_strengths": "&opts.dlss5_strengths",
    "dlss5_intensity": "&opts.dlss5_intensity",
    "dlss5_local_structure": "&opts.dlss5_local_structure",
    "dlss5_local_tone": "&opts.dlss5_local_tone",
    "dlss5_skin": "&opts.dlss5_skin",
    "dlss5_auto_mask": "&opts.dlss5_auto_mask",
    "dlss5_highlight": "&opts.dlss5_highlight",
    "dlss5_model": "&opts.dlss5_model",
    "dlss_model": "&opts.dlss_model",
    "dlss_pre_bloom": "&opts.dlss_pre_bloom",
    "draws_line": "&opts.fps_dev_show[2]",
    "draws_skipped_line": "&opts.fps_dev_show[5]",
    "drs_min_scale": "&opts.drs_min_scale",
    "dualsense_hd_haptics": "&opts.ds_hd_haptics",
    "dualsense_hd_triggers": "&opts.ds_hd_triggers",
    "dualsense_light_bar": "&opts.dualsense_light_bar",
    "touchpad_map_pause": "&opts.touchpad_map_pause",
    "hookshot_deep_fire": "&opts.hookshot_deep_fire",
    "hookshot_cancel": "&opts.hookshot_cancel",
    "dualsense_crisp_notes": "&opts.dualsense_crisp_notes",
    "rumble_low_boost": "&opts.rumble_low_boost",
    "xbox_rumble_direct": "&opts.xbox_rumble_direct",
    "xbox_rumble_detail": "&opts.xbox_rumble_detail",
    "xbox_rumble_accents": "&opts.xbox_rumble_accents",
    "xbox_trigger_mix": "&opts.xbox_trigger_mix",
    "dynamic_resolution": "&dyn_res_ui",
    "fast_forward_speed": "&opts.fast_forward_speed",   # (#2800: system/gameplay's Fast-forward speed, an area mod's setting)
    "fast_forward_trigger": "&opts.fast_forward_trigger",   # (#2800: system/gameplay's Fast-forward trigger, an area mod's setting)
    "field_of_view": "&opts.fov",
    "fill_title_screen": "game:WIDESCREEN",   # (new with the widescreen system mod's Fill title screen)
    "fps_counter": "&opts.show_fps",
    "fps_counter_load": "game:FPS_COUNTER",   # (new: the CPU, GPU, RAM and VRAM lines, at every level)
    "fps_counter_position": "&opts.fps_corner",
    "fps_counter_size": "&opts.fps_size",
    "fps_graph_slowmo": "game:FPS_COUNTER",   # (new: the graph's hidden slow motion, a developer's check)
    "fog_ground_absorption": "&profiles[ground][absorption]",
    "fog_ground_emission": "&profiles[ground][emission]",
    "fog_ground_emission_percent": "&profiles[ground][emission]",
    "fog_ground_enabled": "&profiles[ground][enabled]",
    "fog_ground_far_density": "&profiles[ground][far_density]",
    "fog_ground_near_density": "&profiles[ground][near_density]",
    "fog_ground_noise": "&profiles[ground][noise]",
    "fog_ground_rayleigh": "&profiles[ground][rayleigh]",
    "fog_ground_scattering": "&profiles[ground][mie]",
    "fog_ground_scattering_percent": "&profiles[ground][mie]",
    "fog_preset": "&selected_preset",
    "fog_sky_absorption": "&profiles[sky][absorption]",
    "fog_sky_emission": "&profiles[sky][emission]",
    "fog_sky_emission_percent": "&profiles[sky][emission]",
    "fog_sky_enabled": "&profiles[sky][enabled]",
    "fog_sky_far_density": "&profiles[sky][far_density]",
    "fog_sky_near_density": "&profiles[sky][near_density]",
    "fog_sky_noise": "&profiles[sky][noise]",
    "fog_sky_rayleigh": "&profiles[sky][rayleigh]",
    "fog_sky_scattering": "&profiles[sky][mie]",
    "fog_sky_scattering_percent": "&profiles[sky][mie]",
    "fog_use_global_settings": "&use_global",
    "fog_volumetric_off": "&master",
    "frame_generation": "&opts.framegen",
    "frame_generation_by": "&opts.framegen_by",
    "dlss_fg_through": "&opts.dlss_fg_through",   # (main #2926: who runs DLSS FG, NVIDIA Streamline or NGX)
    "frame_generation_multiplier": "&fg_mult_ui",
    "frame_generation_target": "&opts.framegen_target",
    "frame_pacing": "&opts.pace",
    "frame_rate_cap": "&opts.fps_cap",
    "frame_rate_cap_custom": "&opts.fps_cap_custom",
    "fsr4_model": "&opts.fsr4_model",
    "fullscreen": "&opts.fullscreen",
    "fullscreen_monitor": "&monitor_pick",
    "fullscreen_mode": "&opts.fullscreen_mode",   # (new with the Fullscreen mode row, 2026-12-05)
    "game_aa": "&opts.game_aa",   # (new with the Anti-aliasing row, 2026-12-05)
    "game_language": "&opts.game_lang",
    "game_queue_priority": "&opts.game_queue_priority",
    "game_speed": "&opts.realtime",
    "grass_distance": "&opts.grass_distance",
    "save_autosaves": "game:SAVE_SLOTS",   # (new with the save slots system mod, 2026-11-29)
    "sim_turf_actor_blades": "&turf_density",
    "sim_turf_actor_fade_start": "&turf_fade_start",
    "sim_turf_actor_preset": "&turf_preset",
    "sim_turf_actor_reach": "&turf_reach",
    "sim_turf_actor_renderer": "&turf_renderer",
    "gpu_device": "&opts.gpu_device",
    "gpu_slot_waits_line": "&opts.fps_dev_show[8]",
    "handheld_profile": "&opts.handheld",
    "hdr": "&opts.hdr",
    "hdr_contrast": "&opts.hdr_contrast",
    "hdr_paper_white": "&opts.hdr_white",
    "hdr_peak_brightness": "&opts.hdr_peak",
    "hdr_tone_mapper": "&opts.hdr_tonemap",
    "headset": "&opts.headset",
    "hud_buttons_scale": "&opts.hud_buttons_scale",
    "hud_buttons_x": "&opts.hud_buttons_x",
    "hud_buttons_y": "&opts.hud_buttons_y",
    "hud_health_scale": "&opts.hud_health_scale",
    "hud_health_x": "&opts.hud_health_x",
    "hud_health_y": "&opts.hud_health_y",
    "hud_minimap_scale": "&opts.hud_minimap_scale",
    "hud_minimap_x": "&opts.hud_minimap_x",
    "hud_minimap_y": "&opts.hud_minimap_y",
    "hud_layout": "&opts.hud_layout",
    "intel_quick_compute_builds": "&opts.intel_quick",
    "intel_shader_compiles": "&opts.intel_compiles",
    "invert_aim_x": "&opts.invert_aim_x",   # (#1084: new, the Invert aiming rows)
    "invert_aim_y": "&opts.invert_aim_y",
    "invert_camera_x": "&opts.invert_cam_x",
    "invert_camera_y": "&opts.invert_cam_y",
    "invert_motion_x": "&opts.gyro_inv_x",
    "invert_motion_y": "&opts.gyro_inv_y",
    "invert_mouse_horizontal": "&opts.mouse_invert_x",
    "invert_mouse_vertical": "&opts.mouse_invert",
    "ocarina_controls": "&opts.ocarina_controls",   # (new with the Ocarina controls row, kingo's #1303: an area mod's)
    "layout_preset": "&opts.pad_layout",
    "menu_language": "&opts.menu_lang",
    "menu_shortcut": "&opts.menu_shortcut",
    "menu_size": "&opts.menu_size",
    "menu_theme": "&opts.menu_theme",
    "microphone": "&opts.mic",
    "microphone_gain": "&opts.microphone_gain",
    "motion_controls": "&opts.gyro",
    "motion_deadzone": "&opts.gyro_deadzone",
    "motion_sensitivity_x": "&opts.gyro_sens_x",
    "motion_sensitivity_y": "&opts.gyro_sens_y",
    "pad_speaker_volume": "&opts.pad_speaker_volume",
    "pad_speaker_sync": "&opts.pad_speaker_sync",
    "pad_speaker_headphones": "&opts.pad_speaker_headphones",
    "pad_speaker_headphone_volume": "&opts.pad_speaker_headphone_volume",
    "pad_speaker_navi_voice": "&opts.pad_speaker[0]",
    "pad_speaker_navi_sound": "&opts.pad_speaker[1]",
    "pad_speaker_target": "&opts.pad_speaker[2]",
    "pad_speaker_ocarina": "&opts.pad_speaker[3]",
    "pad_speaker_pickup": "&opts.pad_speaker[4]",
    "pad_speaker_item": "&opts.pad_speaker[5]",
    "pad_speaker_fairy": "&opts.pad_speaker[6]",
    "pad_speaker_ui": "&opts.pad_speaker[7]",
    "pad_speaker_agony": "&opts.pad_speaker[8]",
    "pad_speaker_low_health": "&opts.pad_speaker[9]",
    "pad_speaker_fishing": "&opts.pad_speaker[10]",
    "pad_speaker_bottle": "&opts.pad_speaker[11]",
    "mouse_aim_sensitivity": "&opts.mouse_aim_sensitivity",   # (new with the native mouse's aims, 2026-12-04)
    "mouse_camera": "&opts.mouse_native",
    "mouse_sensitivity": "&opts.mouse_sens",
    "mute_in_background": "&opts.mute_background",
    "nfc_tag": "&nfc_choice",
    "nvidia_reflex": "&opts.reflex",
    "output_device": "&output_pick",
    "output_res": "&opts.output_res",
    "pause_in_background": "&opts.pause_background",   # (2026-11-28)
    "pipelines_built_line": "&opts.fps_dev_show[7]",
    "present_queue": "&opts.present_queue",
    "quality_preset": "&opts.preset",
    "queue_submits_line": "&opts.fps_dev_show[9]",
    "render_passes_line": "&opts.fps_dev_show[4]",
    "reshade_preset": "&opts.reshade",
    "reshade_user_pick": "&user_pick",
    "resolution": "&opts.resolution",
    "robust_buffers": "&opts.robust",
    "rumble_strength": "&opts.rumble",
    "sampler_cache": "&opts.sampler_cache",
    "shadow_resolution": "&opts.shadow_res",
    # (the Ray tracing rows, new with the ray tracing port, 2026-12-01: a setting of the graphics mod from the start, no legacy line)
    "rt_ambient_occlusion": "&env:RX_VK_RT",
    "rt_global_illumination": "&env:RX_VK_RT",
    "rt_lantern_lights": "&env:RX_VK_RT",
    "rt_reflections": "&env:RX_VK_RT",
    "rt_reflections_roughness": "&env:RX_VK_RT",
    "rt_sun_shadows": "&env:RX_VK_RT",
    "rt_lamp_shadows": "&env:RX_VK_RT",
    "ray_tracing_preset": "&env:RX_VK_RT",   # (the Ray tracing preset over those rows, 2026-12-03)
    "shadow_steady_fit": "game:SHADOWS",   # (new with the shadows system mod: Shadow resolution's steady fit)
    "sharpness": "&opts.sharpness",
    "skip_cinematics": "&opts.skip_cinematics",
    "skip_opening": "&opts.skip_opening",
    "skip_title_screen": "&opts.skip_title",
    "skip_upscaler_wait": "&opts.skip_upscaler_wait",
    "sprint": "&opts.sprint",
    "stick_dead_zone": "&opts.stick_dead_zone",
    "stick_range": "&opts.stick_range",   # (#1349: new, the Stick range row)
    "text_size": "&opts.text_size",
    "text_speed": "&opts.text_speed",
    "texture_uploads_line": "&opts.fps_dev_show[6]",
    "textures_line": "&opts.fps_dev_show[1]",
    "threaded_rendering": "&opts.threaded_rendering",
    "ultrawide": "&opts.ultrawide",
    "ultrawide_menus": "&opts.wide_menus",
    "upscaling": "&opts.upscale",
    "version_and_hardware_at_every_level": "&opts.fps_version_always",
    "vibration": "&opts.vibration",
    "volume": "&opts.volume",
    "vram_line": "&opts.fps_dev_show[0]",
    "vsync": "&opts.vsync",
    "walk_mode": "&opts.walk_mode",
    "walk_speed": "&opts.walk_speed",
    "write-backs_line": "&opts.fps_dev_show[10]",
    # (the device policy's switches, hidden settings of the developer mod since area 2 (2026-11-30): what the switch was)
    "buffer_mirrors": "&env:RX_VK_MIRROR",
    "split_ub_flush": "&env:RX_VK_SPLIT_UBFLUSH",
    "ub_snapshot": "&env:RX_VK_UB_SNAPSHOT",
    "batch_submits": "&env:RX_VK_BATCH",
    "compute_builds_serial": "&env:RX_VK_COMPUTE_SERIAL",
    "pcache_fetch_lock": "&env:RX_VK_PCACHE_FETCH_LOCK",
    "split_before_draw": "&env:RX_VK_SPLIT_BEFORE_DRAW",
    "occlusion_copy": "&env:RX_VK_OCC_COPY",
    "acquire_ahead": "&env:RX_VK_ACQUIRE_AHEAD",
    "mesh_strict_fmul": "&env:RX_VK_MESH_STRICT_FMUL",
    "bc_copy_per_layer": "&env:RX_VK_BC_COPY_PER_LAYER",
    "a2c_in_pipeline": "&env:RX_VK_A2C_IN_PIPELINE",
    "fsr4_tune": "&env:RX_VK_FSR4_TUNE",
    "position_invariant": "&env:RX_VK_NO_INVARIANT",
    "capture_spare_mb": "&env:RX_VK_CAP_SPARE_MB",
    "staging_keep_mb": "&env:RX_VK_STAGING_KEEP_MB",
    "background_workers": "&env:RX_VK_WORKERS",
    "fetch_bounds": "&env:RX_VK_FETCH_BOUNDS",
    "nan_bits": "&env:RX_VK_NAN_BITS",
    "gather_offset": "&env:RX_VK_GATHER_OFFSET",
    # (renderer tuning switches, hidden settings of the developer mod since area 2 (2026-11-30))
    "batch_max": "&env:RX_VK_BATCH_MAX",
    "evict_min_unused": "&env:RX_VK_EVICT_MIN_UNUSED",
    "mirror_hot_mb": "&env:RX_VK_MIRROR_HOT_MB",
    "descriptor_pool_div": "&env:RX_VK_DESC_POOL_DIV",
    "framegen_radius": "&env:RX_VK_FRAMEGEN_RADIUS",
    # (more renderer tuning switches, hidden settings of the developer mod since area 2 (2026-11-30))
    "capture_eager_captures": "&env:RX_VK_CAPTURE_EAGER",
    "capture_pool_mb": "&env:RX_VK_CAPTURE_POOL_MB",
    "bc_idle_seconds": "&env:RX_VK_BC_IDLE_S",
    "bare_read_mb": "&env:RX_VK_BARE_READ_MB",
    "dmabuf_piece_mb": "&env:RX_VK_DMABUF_PIECE_MB",
    "mirror_heat_cap_kb": "&env:RX_VK_MIRROR_HEAT_CAP_KB",
    "mirror_small_pct": "&env:RX_VK_MIRROR_SMALL_PCT",
    "texture_capture_max_mb": "&env:RX_VK_TEX_CAPTURE_MAX_MB",
    "load_workers_loading": "&env:RX_VK_LOAD_WORKERS_LOADING",
    "batch_poll_us": "&env:RX_VK_BATCH_POLL_US",
    "clear_cpu_max_bytes": "&env:RX_VK_CLEAR_CPU_MAX",
    "queue_hold_ms": "&env:RX_VK_HOLD_MS",
    "malloc_trim_mb": "&env:RX_VK_MALLOC_TRIM_MB",
    "keep_finalized_mb": "&env:RX_VK_KEEP_FINALIZED_MB",
    "astc_bc_min_mb": "&env:RX_VK_ASTC_BC_MB",
    "staging_idle_seconds": "&env:RX_VK_STAGING_IDLE_S",
    "wait_hold_us": "&env:RX_VK_WAIT_HOLD_US",
    "play_save_start_mb": "&env:RX_VK_PLAY_SAVE_START_MB",
    "load_workers": "&env:RX_VK_LOAD_WORKERS",
    # (renderer tuning switches, hidden settings of the graphics mod since area 2 (2026-11-30))
    "dead_target_sweep_presents": "&env:RX_VK_DEAD_EVERY",
    "dead_target_unused_presents": "&env:RX_VK_DEAD_MIN_UNUSED",
    "compact_pct": "&env:RX_VK_COMPACT_PCT",
    "capture_min_mb": "&env:RX_VK_CAP_MIN_MB",
    # (renderer hw rules at their sites, hidden settings of the graphics mod since area 2 (2026-11-30))
    "astc_bc_all": "&env:RX_VK_ASTC_BC_ALL",
    "mirror_heat": "&env:RX_VK_MIRROR_HEAT",
    # (host tuning switches, hidden settings of host-settings, thread-settings and memory-settings since area 2 (2026-11-30))
    "host_cores": "&env:HOS_CORES",
    "memory_mb": "&env:HOS_MEMORY_MB",
    "guest_memfd": "&env:HOS_GUEST_MEMFD",
    "ws_floor_mb": "&env:HOS_WS_FLOOR_MB",
    "nvn_rec_shift": "&env:HOS_NVN_REC_SHIFT",
    "ocb_preload": "&env:HOS_OCB_PRELOAD",   # (main's #2900, a hidden setting from the start, 2026-11-30)
    "shadow_bucket": "&env:HOS_SHADOW_BUCKET",
    "pad_speaker_buffer_ms": "&env:HOS_PAD_SPEAKER_BUFFER_MS",
    "pad_speaker_gain": "&env:HOS_PAD_SPEAKER_GAIN",
    "pad_speaker_path": "&env:HOS_PAD_SPEAKER_PATH",
    "mouse_decay_pct": "&env:HOS_MOUSE_DECAY",
    "mouse_min_decay_pct": "&env:HOS_MOUSE_MIN_DECAY",
    # (renderer tune and hw switches, hidden settings of renderer-settings, memory-settings, thread-settings and
    # upscaling-settings since area 2b (2026-11-30))
    "astc_chunk_mpx": "&env:RX_VK_ASTC_CHUNK_MPX",
    "avail_reserve_mb": "&env:RX_VK_AVAIL_RESERVE_MB",
    "bc_layers": "&env:RX_VK_BC_LAYERS",
    "bc_small_layers": "&env:RX_VK_BC_SMALL_LAYERS",
    "capture_threads": "&env:RX_VK_CAPTURE_THREADS",
    "commit_reserve_mb": "&env:RX_VK_COMMIT_RESERVE_MB",
    "compact_min_free_mb": "&env:RX_VK_COMPACT_MB",
    "compute_compiles_at_once": "&env:RX_VK_COMPUTE_AT_ONCE",
    "compute_phi_limit": "&env:RX_VK_COMPUTE_PHI_LIMIT",
    "compute_pin": "&env:RX_VK_COMPUTE_PIN",
    "compute_warm_apart": "&env:RX_VK_COMPUTE_WARM_APART",
    "dlssg_hold_us": "&env:RX_VK_DLSSG_HOLD",
    "dlssg_hold_grid_us": "&env:RX_VK_DLSSG_HOLD_GRID",
    "dlssg_toggle_us": "&env:RX_VK_DLSSG_TOGGLE",
    "dlss_actor_reach": "&env:RX_VK_DLSS_ACTOR_REACH",
    "dlss_actor_tolerance": "&env:RX_VK_DLSS_ACTOR_TOL",
    "dlss_lod_offset_centi": "&env:RX_VK_DLSS_LOD_OFFSET",
    "drop_shader_modules": "&env:RX_VK_DROP_MODULES",
    "equal_depth_bias": "&env:RX_VK_EQ_BIAS",
    "fallback_call_limit": "&env:RX_VK_FALLBACK_CALL_LIMIT",
    "fallback_phi_limit": "&env:RX_VK_FALLBACK_PHI_LIMIT",
    "frag_shuffle_fallback": "&env:RX_VK_FRAG_SHUFFLE_FALLBACK",
    "frame_gate_ms": "&env:RX_VK_FRAME_GATE_MS",
    "fx_budget_us": "&env:RX_VK_FX_BUDGET_US",
    "global_table_loop": "&env:RX_VK_GM_LOOP",
    "gpu_clock": "&env:RX_VK_GPU_CLOCK",
    "gpu_hang_seconds": "&env:RX_VK_GPU_HANG_SEC",
    "hold_gpu_ms": "&env:RX_VK_HOLD_GPU_MS",
    "image_block_mb": "&env:RX_VK_IMAGE_BLOCK_MB",
    "image_prealloc_blocks": "&env:RX_VK_IMAGE_PREALLOC",
    "import_cap_mb": "&env:RX_VK_IMPORT_CAP_MB",
    "import_chunk_mb": "&env:RX_VK_IMPORT_CHUNK_MB",
    "import_high_pct": "&env:RX_VK_IMPORT_HIGH",
    "import_low_pct": "&env:RX_VK_IMPORT_LOW",
    "import_span_mb": "&env:RX_VK_IMPORT_SPAN_MB",
    "keep_retired_imports": "&env:RX_VK_KEEP_RETIRED",
    "keep_shader_modules": "&env:RX_VK_KEEP_MODULES",
    "late_defer": "&env:RX_VK_LATE_DEFER",
    "low_vram_mips": "&env:RX_VK_LOW_VRAM_MIPS",
    "mesh_count_word": "&env:RX_VK_MESH_COUNT_WORD",
    "mesh_first_word": "&env:RX_VK_MESH_FIRST_WORD",
    "mesh_global_attrs": "&env:RX_VK_MESH_GLOBAL_ATTRS",
    "mesh_ind_count_word": "&env:RX_VK_MESH_IND_COUNT_WORD",
    "program_load": "&env:RX_VK_LOAD",
    "mesh_fallback_lanes": "&env:RX_VK_MESH_LANES",   # (a switch that became a hidden setting, 2026-11-30)
    "mesh_fallback_pages": "&env:RX_VK_MESH_PAGES",   # (a switch that became a hidden setting, 2026-11-30)
    "mesh_optimizer": "&env:RX_VK_MESH_OPT",   # (a switch that became a hidden setting, 2026-11-30)
    "mesh_program_path": "&env:RX_VK_MESH_SHADERS",   # (a switch that became a hidden setting, 2026-11-30)
    "mirror_budget_mb": "&env:RX_VK_MIRROR_MB",   # (a switch that became a hidden setting, 2026-11-30)
    "mma_stage_b": "&env:RX_VK_MMA_STAGE_B",   # (a switch that became a hidden setting, 2026-11-30)
    "mma_unroll": "&env:RX_VK_MMA_UNROLL",   # (a switch that became a hidden setting, 2026-11-30)
    "native_float_add": "&env:RX_VK_NATIVE_FADD",   # (a switch that became a hidden setting, 2026-11-30)
    "part_first_draws": "&env:RX_VK_PART_FIRST",   # (a switch that became a hidden setting, 2026-11-30)
    "part_max_draws": "&env:RX_VK_PART_MAX",   # (a switch that became a hidden setting, 2026-11-30)
    "part_min_draws": "&env:RX_VK_PART_MIN",   # (a switch that became a hidden setting, 2026-11-30)
    "perf_summary_seconds": "&env:RX_VK_PERF_INTERVAL",   # (a switch that became a hidden setting, 2026-11-30)
    "reactive_max_pct": "&env:RX_VK_REACTIVE_MAX",   # (a switch that became a hidden setting, 2026-11-30)
    "reactive_scale_pct": "&env:RX_VK_REACTIVE_SCALE",   # (a switch that became a hidden setting, 2026-11-30)
    "readback_early_gap": "&env:RX_VK_READBACK_EARLY_GAP",   # (a switch that became a hidden setting, 2026-11-30)
    "retire_min_seconds": "&env:RX_VK_RETIRE_MIN_SECS",   # (a switch that became a hidden setting, 2026-11-30)
    "retire_seconds": "&env:RX_VK_RETIRE_SECS",   # (a switch that became a hidden setting, 2026-11-30)
    "sparse_keep": "&env:RX_VK_SPARSE_KEEP",   # (a switch for a week, a hidden setting with its policy)
    "sparse_spare_mb": "&env:RX_VK_SPARSE_SPARE_MB",   # (a switch that became a hidden setting, 2026-11-30)
    "target_pool_idle_presents": "&env:RX_VK_POOL_IDLE",   # (a switch that became a hidden setting, 2026-11-30)
    "target_pool_hold": "&env:RX_VK_TARGET_POOL_HOLD",   # (main's #2843, a hidden setting from the start, 2026-11-30)
    "target_pool_mb": "&env:RX_VK_TARGET_POOL_MB",   # (a switch that became a hidden setting, 2026-11-30)
    "target_reuse_memory": "&env:RX_VK_TARGET_REUSE_MEMORY",   # (a switch that became a hidden setting, 2026-11-30)
    "task_mesh_cap": "&env:RX_VK_TASK_CAP",   # (a switch that became a hidden setting, 2026-11-30)
    "task_mesh_fallback": "&env:RX_VK_TASK_MESH_FALLBACK",   # (a switch that became a hidden setting, 2026-11-30)
    "texture_ahead_us": "&env:RX_VK_TEX_AHEAD_MS",   # (a switch that became a hidden setting, 2026-11-30)
    "texture_budget_mb": "&env:RX_VK_VRAM_MB",   # (a switch that became a hidden setting, 2026-11-30)
    "timestamp_scale_milli": "&env:RX_VK_TS_SCALE",   # (a switch that became a hidden setting, 2026-11-30)
    "upload_budget_us": "&env:RX_VK_UPLOAD_BUDGET_MS",   # (a switch that became a hidden setting, 2026-11-30)
    "writeback_max_kb": "&env:RX_VK_WB_MAX_KB",   # (a switch that became a hidden setting, 2026-11-30)
    "writeback_probation": "&env:RX_VK_WB_PROBATION",   # (a switch that became a hidden setting, 2026-11-30)
    "writeback_shadow_mb": "&env:RX_VK_WB_SHADOW_MB",   # (a switch that became a hidden setting, 2026-11-30)
}

# (the rows that moved into system mods: the value FROZEN names is kept now by the owning mod's setting of the same key,
# "game:<owner>", the owning system mod's name upper-cased (skip-title SKIP_TITLE); Debug tools and Damage taken, the
# renderer's Debug tab rows until its own drawing went, are the cheats and damage mods' rows now)
MOVED = {
    "&opts.discord": "game:DISCORD",
    "&opts.pad_speaker[0]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[1]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[2]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[3]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[4]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[5]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[6]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[7]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[8]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[9]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[10]": "game:CONTROLLER_SPEAKER",
    "&opts.pad_speaker[11]": "game:CONTROLLER_SPEAKER",
    "&opts.disable_camera_centering": "game:CAMERA_CENTERING",
    "&opts.fov": "game:FOV",
    "&opts.skip_opening": "game:SKIP_TITLE",
    "&opts.skip_title": "game:SKIP_TITLE",
    "&opts.text_size": "game:TEXT",
    "&opts.text_speed": "game:TEXT",
    "&opts.wide_menus": "game:WIDESCREEN",
    "&opts.crt_filter": "game:CRT",
    "&opts.crt_lines": "game:CRT",
    "&opts.colour_vision": "game:COLOUR_VISION",
    "&opts.shadow_res": "game:SHADOWS",
    "&opts.sprint": "game:SPRINT_WALK",
    "&opts.walk_mode": "game:SPRINT_WALK",
    "&opts.walk_speed": "game:SPRINT_WALK",
    "&opts.hud_layout": "game:WIDESCREEN",
    "&opts.hud_health_x": "game:WIDESCREEN",
    "&opts.hud_health_y": "game:WIDESCREEN",
    "&opts.hud_health_scale": "game:WIDESCREEN",
    "&opts.hud_buttons_x": "game:WIDESCREEN",
    "&opts.hud_buttons_y": "game:WIDESCREEN",
    "&opts.hud_buttons_scale": "game:WIDESCREEN",
    "&opts.hud_minimap_x": "game:WIDESCREEN",
    "&opts.hud_minimap_y": "game:WIDESCREEN",
    "&opts.hud_minimap_scale": "game:WIDESCREEN",
    "&opts.damage_taken": "game:DAMAGE",
    "&opts.hdr": "game:HDR",
    "&opts.hdr_contrast": "game:HDR",
    "&opts.hdr_white": "game:HDR",
    "&opts.hdr_peak": "game:HDR",
    "&opts.hdr_tonemap": "game:HDR",
    "&opts.debug_tools": "game:CHEATS",
    # (the grass system mod: Grass distance. The Simulated turf page's rows around Link, #2772, are system/graphics' settings,
    # an area mod's: the renderer's turf takes them from the game's snapshot, gpu/vk/settings/sim_turf.cpp)
    "&opts.grass_distance": "game:GRASS",
    # (the FPS counter, #2434: the system mod fps-counter's, which draws it on the mods' UI from longshot/stats)
    "&opts.show_fps": "game:FPS_COUNTER",
    "&opts.fps_corner": "game:FPS_COUNTER",
    "&opts.fps_size": "game:FPS_COUNTER",
    "&opts.fps_version_always": "game:FPS_COUNTER",
    "&opts.fps_dev_show[0]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[1]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[2]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[3]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[4]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[5]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[6]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[7]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[8]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[9]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[10]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[11]": "game:FPS_COUNTER",
    "&opts.fps_dev_show[12]": "game:FPS_COUNTER",
}
# (keys players' files may hold that nothing reads since the clean break (the mod API's: the system mods' old lines are not
# carried over): their old owner's, so no row takes one again and reads a stale line)
RETIRED = {
    "discord_status": "game:DISCORD",
    # The old Rayleigh keys did not drive the combined scattering control.
    "fog_ground_rayleigh": FROZEN["fog_ground_rayleigh"],   # (a key a line: longshot-game's settings_now test reads them)
    "fog_sky_rayleigh": FROZEN["fog_sky_rayleigh"],
}
# (the system mods' rows that save no line: the cheats mod's rows, which hold for the run only (game/mods/cheats
# settings.rs PER_RUN), and the HUD's Reset button)
GAME_NOT_SAVED = {"heart_protection", "invincible", "no-clip_flight", "double-tap_to_fly", "free_camera", "movement_speed", "reset_hud_placement",
                  # (the Debug tools' actions, the cheats mod's rows for the run: game/mods/cheats debug_tab.rs; its
                  # inventory's rows, inv_*, are kept for the run and none is in FROZEN)
                  "mark_position", "return_to_mark", "clock_hour", "set_time", "teleport_to", "teleport", "switch_age"}


def fail(message):
    print("FAIL: " + message)
    sys.exit(1)


def declarations():
    """{key: (mod folder, declaration)} of every mod's settings (game/mods/*/mod.toml)"""
    sys.path.insert(0, str(ROOT / "scripts"))
    from devtools import mod_manifest
    out = {}
    for folder in sorted((ROOT / "game" / "mods").iterdir()):
        if mod_manifest.has(folder):
            for s in mod_manifest.read(folder).get("settings", []):
                if s["id"] in out:
                    fail("two mods declare %s: %s and %s" % (s["id"], out[s["id"]][0], folder.name))
                out[s["id"]] = (folder.name, s)
    return out


# (the area mods: the renderer's rows' settings since the cutover, #2434 f; their keys' values in FROZEN are "&opts.x")
AREAS = {"audio", "controls", "developer", "fog", "gameplay", "graphics", "interface"}
# (the system mods of the switches' hidden settings since area 2 (2026-11-30): a key whose value in FROZEN is "&env:<switch>"
# may be theirs)
SWITCH_SETTINGS = {"renderer-settings", "memory-settings", "thread-settings", "upscaling-settings", "host-settings"}
# (a saved setting that is no line of its own: Custom output size is a text view of output_res's line (codec outputText))
VIEWS_OF_A_LINE = {"custom_output_size"}


def main():
    decls = declarations()
    # (every saved key is a declaration's (#2434 f): a setting kept in the options file, or one kept for the run that
    # FROZEN holds (Dynamic resolution, a view of the Render resolution); a binding's lines are the Controls page's own)
    saved = {k: v for k, v in decls.items()
             if v[1].get("type") != "binding" and k not in GAME_NOT_SAVED and k not in VIEWS_OF_A_LINE and
             (v[1].get("store") == "options" or (v[1].get("store") == "run" and k in FROZEN))}
    if len(saved) < 100:
        fail("read only %d saved settings from the mods' declarations" % len(saved))
    keys = set(saved) | set(RETIRED)
    gone = sorted(set(FROZEN) - keys)
    if gone:
        fail("keys players' files hold are gone or changed (their values would be lost): %s" % gone)
    new = sorted(keys - set(FROZEN))
    if new:
        fail("new keys: add them to FROZEN in this file, on purpose: %s" % new)
    # (a key stays with its value's owner, so a swap of two rows' keys moves no player's setting: a renderer row's key an
    # area mod's, a moved row's the system mod MOVED names)
    for key, (folder, s) in sorted(saved.items()):
        held = MOVED.get(FROZEN[key], FROZEN[key])
        owner = folder.replace("-", "_").upper()
        if held.startswith("game:"):
            if held != "game:" + owner:
                fail("%s: declared by %s, where players' files hold it as %s's" % (key, folder, held[5:]))
        elif folder not in AREAS and not (held.startswith("&env:") and folder in SWITCH_SETTINGS):
            fail("%s: declared by %s, where players' files hold the renderer's %s (an area mod's now)" % (key, folder, held))
    print("PASS: %d saved settings, each with its key; %d keys as players' files hold them" % (len(saved), len(FROZEN)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
