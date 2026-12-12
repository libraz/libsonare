"""ctypes structure and constant definitions for libsonare."""

from __future__ import annotations

import ctypes

from ._cstruct import CStruct

# Cancellation callback: int(void* user_data), nonzero requests cancellation.
# Maps to SonareCancelCallback in sonare_c.h.
SonareCancelCallback = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p)

# --- C structures ---


class SonareDiagnostic(CStruct):
    """Maps to SonareDiagnostic in sonare_c_types_functions.h."""

    _c_init_ = "sonare_diagnostic_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("code", ctypes.c_char_p),
        ("message", ctypes.c_char_p),
        ("severity", ctypes.c_int32),
    ]


class SonareDownmixOptions(CStruct):
    """Maps to SonareDownmixOptions in sonare_c_types_functions.h."""

    _c_init_ = "sonare_downmix_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("include_lfe", ctypes.c_int32),
        ("normalize", ctypes.c_int32),
    ]


class SonareAudioFileOptions(CStruct):
    """Maps to SonareAudioFileOptions in sonare_c_types_functions.h."""

    _c_init_ = "sonare_audio_file_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("channel_index", ctypes.c_int32),
    ]


class SonareAudioTags(CStruct):
    """Maps to SonareAudioTags in sonare_c_types_functions.h."""

    _fields_ = [
        ("keys", ctypes.POINTER(ctypes.c_char_p)),
        ("values", ctypes.POINTER(ctypes.c_char_p)),
        ("count", ctypes.c_size_t),
    ]


class SonareEncodeOptions(CStruct):
    """Maps to SonareEncodeOptions in sonare_c_types_functions.h."""

    _c_init_ = "sonare_encode_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("format", ctypes.c_char_p),
        ("bit_depth", ctypes.c_int32),
        ("quality", ctypes.c_float),
        ("tags", ctypes.POINTER(SonareAudioTags)),
    ]


# SonarePitchCorrectionConfig.target_mode values.
SONARE_PITCH_TARGET_FIXED_MIDI = 0
SONARE_PITCH_TARGET_SCALE = 1


class SonarePitchCorrectionConfig(CStruct):
    """Maps to SonarePitchCorrectionConfig in sonare_c.h."""

    _c_init_ = "sonare_pitch_correction_config_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("target_mode", ctypes.c_int32),
        ("target_midi", ctypes.c_float),
        ("scale_root", ctypes.c_int32),
        ("scale_mode_mask", ctypes.c_uint32),
        ("scale_reference_midi", ctypes.c_float),
        ("retune_amount", ctypes.c_float),
        ("max_correction_semitones", ctypes.c_float),
        ("retune_speed_ms", ctypes.c_float),
        ("vibrato_threshold_cents", ctypes.c_float),
    ]


class SonareKey(CStruct):
    """Maps to SonareKey in sonare_c.h."""

    _fields_ = [
        ("root", ctypes.c_int32),
        ("mode", ctypes.c_int32),
        ("confidence", ctypes.c_float),
    ]


class SonareKeyCandidate(CStruct):
    """Maps to SonareKeyCandidate in sonare_c.h."""

    _fields_ = [
        ("key", SonareKey),
        ("correlation", ctypes.c_float),
    ]


class SonareOnsetDetectConfig(CStruct):
    """Maps to SonareOnsetDetectConfig in sonare_c_types_functions.h."""

    _c_init_ = "sonare_onset_detect_config_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("n_fft", ctypes.c_int32),
        ("hop_length", ctypes.c_size_t),
        ("threshold", ctypes.c_float),
        ("pre_max", ctypes.c_int32),
        ("post_max", ctypes.c_int32),
        ("pre_avg", ctypes.c_int32),
        ("post_avg", ctypes.c_int32),
        ("delta", ctypes.c_float),
        ("wait", ctypes.c_int32),
        ("backtrack", ctypes.c_uint8),
        ("reserved", ctypes.c_uint8 * 3),
        ("backtrack_range", ctypes.c_int32),
    ]


class SonareTimeSignature(CStruct):
    """Maps to SonareTimeSignature in sonare_c.h."""

    _fields_ = [
        ("numerator", ctypes.c_int32),
        ("denominator", ctypes.c_int32),
        ("confidence", ctypes.c_float),
    ]


class SonareEngineTelemetry(CStruct):
    """Maps to SonareEngineTelemetry in sonare_c.h."""

    _fields_ = [
        ("type", ctypes.c_int32),
        ("error", ctypes.c_int32),
        ("render_frame", ctypes.c_int64),
        ("timeline_sample", ctypes.c_int64),
        ("audible_timeline_sample", ctypes.c_int64),
        ("graph_latency_samples_q8", ctypes.c_int32),
        ("value", ctypes.c_uint32),
    ]


class SonareClipPageRequest(CStruct):
    """Maps to SonareClipPageRequest in sonare_c.h."""

    _fields_ = [
        ("clip_id", ctypes.c_uint32),
        ("channel", ctypes.c_uint32),
        ("sample", ctypes.c_int64),
    ]


SONARE_METER_MAX_CHANNELS = 8
SONARE_METER_MAX_INSERTS = 128


class SonareMeterTelemetryRecord(CStruct):
    """Maps to SonareMeterTelemetryRecord in sonare_c.h."""

    _fields_ = [
        ("target_id", ctypes.c_uint32),
        ("render_frame", ctypes.c_int64),
        ("seq", ctypes.c_uint64),
        ("num_channels", ctypes.c_int32),
        ("peak_db", ctypes.c_float * SONARE_METER_MAX_CHANNELS),
        ("rms_db", ctypes.c_float * SONARE_METER_MAX_CHANNELS),
        ("true_peak_dbtp", ctypes.c_float * SONARE_METER_MAX_CHANNELS),
        ("max_true_peak_dbtp", ctypes.c_float),
        ("correlation", ctypes.c_float),
        ("mono_compat_width", ctypes.c_float),
        ("momentary_lufs", ctypes.c_float),
        ("short_term_lufs", ctypes.c_float),
        ("integrated_lufs", ctypes.c_float),
        ("gain_reduction_db", ctypes.c_float),
        ("dropped_records", ctypes.c_uint32),
        ("input_peak_db", ctypes.c_float * SONARE_METER_MAX_CHANNELS),
    ]


class SonareExternalMidiEvent(CStruct):
    """Maps to SonareExternalMidiEvent in sonare_c.h."""

    _fields_ = [
        ("destination_id", ctypes.c_uint32),
        ("byte_count", ctypes.c_uint32),
        ("render_frame", ctypes.c_int64),
        ("bytes", ctypes.c_uint8 * 3),
        ("reserved", ctypes.c_uint8 * 5),
    ]


SONARE_SCOPE_MAX_BANDS = 64
SONARE_SCOPE_MAX_POINTS = 32


class SonareScopeTelemetryRecord(CStruct):
    """Maps to SonareScopeTelemetryRecord in sonare_c.h."""

    _fields_ = [
        ("target_id", ctypes.c_uint32),
        ("render_frame", ctypes.c_int64),
        ("seq", ctypes.c_uint64),
        ("dropped_records", ctypes.c_uint32),
        ("band_count", ctypes.c_uint32),
        ("bands", ctypes.c_float * SONARE_SCOPE_MAX_BANDS),
        ("point_count", ctypes.c_uint32),
        ("points", ctypes.c_float * (SONARE_SCOPE_MAX_POINTS * 2)),
    ]


class SonareTransportState(CStruct):
    """Maps to SonareTransportState in sonare_c.h."""

    _fields_ = [
        ("playing", ctypes.c_int),
        ("looping", ctypes.c_int),
        ("render_frame", ctypes.c_int64),
        ("sample_position", ctypes.c_int64),
        ("ppq_position", ctypes.c_double),
        ("bpm", ctypes.c_double),
        ("loop_start_ppq", ctypes.c_double),
        ("loop_end_ppq", ctypes.c_double),
        ("sample_rate", ctypes.c_int),
        # Musical position derived from the tempo map (computed every block).
        ("bar_start_ppq", ctypes.c_double),
        ("bar_index", ctypes.c_int64),
        ("time_signature", SonareTimeSignature),
        # One-based beat within the bar plus the fractional beat position; see
        # SonareTransportState in sonare_c_types_engine.h.
        ("beat", ctypes.c_int64),
        ("beat_fraction", ctypes.c_double),
    ]


class SonareParameterInfo(CStruct):
    """Maps to SonareParameterInfo in sonare_c.h."""

    _fields_ = [
        ("id", ctypes.c_uint32),
        ("name", ctypes.c_char * 64),
        ("unit", ctypes.c_char * 16),
        ("min_value", ctypes.c_float),
        ("max_value", ctypes.c_float),
        ("default_value", ctypes.c_float),
        ("rt_safe", ctypes.c_int),
        ("default_curve", ctypes.c_int),
    ]


class SonareAutomationPoint(CStruct):
    """Maps to SonareAutomationPoint in sonare_c.h."""

    _fields_ = [
        ("ppq", ctypes.c_double),
        ("value", ctypes.c_float),
        ("curve_to_next", ctypes.c_int),
    ]


class SonareEngineMarker(CStruct):
    """Maps to SonareEngineMarker in sonare_c.h.

    ``kind`` / ``key_fifths`` / ``key_minor`` occupy the 4-byte padding hole
    after ``id``; the mirror MUST keep this exact layout (id@0, kind@4,
    key_fifths@5, key_minor@6, ppq@8, name@16) or ctypes calls segfault.
    """

    _fields_ = [
        ("id", ctypes.c_uint32),
        ("kind", ctypes.c_uint8),
        ("key_fifths", ctypes.c_int8),
        ("key_minor", ctypes.c_uint8),
        ("ppq", ctypes.c_double),
        ("name", ctypes.c_char * 64),
    ]


class SonareProjectMarker(CStruct):
    """Maps to SonareProjectMarker in sonare_c_project_core.h; the name travels beside it."""

    _fields_ = [
        ("id", ctypes.c_uint32),
        ("kind", ctypes.c_uint8),
        ("key_fifths", ctypes.c_int8),
        ("key_minor", ctypes.c_uint8),
        ("ppq", ctypes.c_double),
    ]


class SonareProjectTrack(CStruct):
    _fields_ = [
        ("id", ctypes.c_uint32),
        ("kind", ctypes.c_uint32),
        ("midi_destination_id", ctypes.c_uint32),
        ("gain", ctypes.c_float),
        ("pan", ctypes.c_float),
        ("mute", ctypes.c_uint8),
        ("solo", ctypes.c_uint8),
        ("reserved", ctypes.c_uint8 * 2),
        ("name", ctypes.c_char * 64),
    ]


class SonareProjectClip(CStruct):
    _fields_ = [
        ("id", ctypes.c_uint32),
        ("track_id", ctypes.c_uint32),
        ("source_id", ctypes.c_uint32),
        ("source_kind", ctypes.c_uint32),
        ("start_ppq", ctypes.c_double),
        ("length_ppq", ctypes.c_double),
        ("source_offset_ppq", ctypes.c_double),
        ("gain", ctypes.c_float),
        ("loop_mode", ctypes.c_uint32),
        ("loop_length_ppq", ctypes.c_double),
        ("fade_in_ppq", ctypes.c_double),
        ("fade_out_ppq", ctypes.c_double),
        ("loop_crossfade_ppq", ctypes.c_double),
        ("fade_in_curve", ctypes.c_uint32),
        ("fade_out_curve", ctypes.c_uint32),
    ]


class SonareProjectSource(CStruct):
    _fields_ = [
        ("id", ctypes.c_uint32),
        ("kind", ctypes.c_uint32),
        ("num_channels", ctypes.c_uint32),
        ("storage_handle_id", ctypes.c_uint32),
        ("sample_rate_hint", ctypes.c_double),
        ("name_or_uri", ctypes.c_char * 128),
    ]


class SonareProjectAudioSourceMetadata(CStruct):
    """Maps to the heap-owned audio-source metadata descriptor."""

    _fields_ = [
        ("content_hash", ctypes.c_char_p),
        ("external_stem_role", ctypes.c_char_p),
    ]


class SonareEngineMetronomeConfig(CStruct):
    """Maps to SonareEngineMetronomeConfig in sonare_c.h."""

    _c_init_ = "sonare_engine_metronome_config_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("enabled", ctypes.c_int),
        ("beat_gain", ctypes.c_float),
        ("accent_gain", ctypes.c_float),
        ("click_samples", ctypes.c_int),
        ("click_sec", ctypes.c_double),
    ]


class SonareEngineClip(CStruct):
    """Maps to SonareEngineClip in sonare_c.h."""

    _c_init_ = "sonare_engine_clip_init"
    _c_init_sized_ = "sonare_engine_clip_init_sized"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("id", ctypes.c_uint32),
        ("track_id", ctypes.c_uint32),
        ("channels", ctypes.POINTER(ctypes.POINTER(ctypes.c_float))),
        ("num_channels", ctypes.c_int),
        ("num_samples", ctypes.c_int64),
        ("start_ppq", ctypes.c_double),
        ("clip_offset_samples", ctypes.c_int64),
        ("length_samples", ctypes.c_int64),
        ("loop", ctypes.c_int),
        ("gain", ctypes.c_float),
        ("fade_in_samples", ctypes.c_int64),
        ("fade_out_samples", ctypes.c_int64),
        ("warp_mode", ctypes.c_int),
        ("warp_anchors", ctypes.c_void_p),
        ("warp_anchor_count", ctypes.c_size_t),
        ("page_provider", ctypes.c_void_p),
        ("fade_reference_offset_samples", ctypes.c_int64),
        ("fade_reference_length_samples", ctypes.c_int64),
    ]


class SonareEngineTrackSend(CStruct):
    """Maps to SonareEngineTrackSend in sonare_c.h."""

    _fields_ = [
        ("bus_id", ctypes.c_uint32),
        ("level_db", ctypes.c_float),
        ("enabled", ctypes.c_int),
        ("send_timing", ctypes.c_int),
    ]


class SonareEngineTrackLane(CStruct):
    """Maps to SonareEngineTrackLane in sonare_c.h."""

    _fields_ = [
        ("track_id", ctypes.c_uint32),
        ("sends", ctypes.POINTER(SonareEngineTrackSend)),
        ("send_count", ctypes.c_size_t),
        ("output_bus_id", ctypes.c_uint32),
        ("source_channel_layout", ctypes.c_uint8),
    ]


class SonareEngineBus(CStruct):
    """Maps to SonareEngineBus in sonare_c_types_engine.h."""

    _fields_ = [
        ("bus_id", ctypes.c_uint32),
        ("gain_db", ctypes.c_float),
        ("channel_layout", ctypes.c_uint8),
        # Bus the output sums into instead of the master mix; 0 = master.
        ("output_bus_id", ctypes.c_uint32),
        # Sends to other buses, same shape as a track lane's sends.
        ("sends", ctypes.POINTER(SonareEngineTrackSend)),
        ("send_count", ctypes.c_size_t),
    ]


class SonareEngineWarpAnchor(CStruct):
    """Maps to SonareEngineWarpAnchor in sonare_c.h."""

    _fields_ = [
        ("warp_sample", ctypes.c_double),
        ("source_sample", ctypes.c_double),
    ]


class SonareEngineCaptureBuffer(CStruct):
    """Maps to SonareEngineCaptureBuffer in sonare_c.h."""

    _fields_ = [
        ("channels", ctypes.POINTER(ctypes.POINTER(ctypes.c_float))),
        ("num_channels", ctypes.c_int),
        ("capacity_frames", ctypes.c_int64),
    ]


class SonareLiveAudioDevice(CStruct):
    """Maps to SonareLiveAudioDevice."""

    _fields_ = [
        ("uid", ctypes.c_char * 256),
        ("name", ctypes.c_char * 256),
        ("input_channels", ctypes.c_int32),
        ("output_channels", ctypes.c_int32),
        ("is_default_input", ctypes.c_int32),
        ("is_default_output", ctypes.c_int32),
        ("nominal_sample_rate", ctypes.c_double),
    ]


class SonareLiveAudioDeviceList(CStruct):
    """Maps to SonareLiveAudioDeviceList."""

    _fields_ = [
        ("items", ctypes.POINTER(SonareLiveAudioDevice)),
        ("count", ctypes.c_size_t),
    ]


class SonareLiveMidiDevice(CStruct):
    """Maps to SonareLiveMidiDevice."""

    _fields_ = [("uid", ctypes.c_char * 256), ("name", ctypes.c_char * 256)]


class SonareLiveMidiDeviceList(CStruct):
    """Maps to SonareLiveMidiDeviceList."""

    _fields_ = [
        ("items", ctypes.POINTER(SonareLiveMidiDevice)),
        ("count", ctypes.c_size_t),
    ]


class SonareLiveSessionConfig(CStruct):
    """Maps to SonareLiveSessionConfig."""

    _c_init_ = "sonare_live_session_config_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("audio_output", ctypes.c_int32),
        ("audio_output_uid", ctypes.c_char_p),
        ("audio_input", ctypes.c_int32),
        ("audio_input_uid", ctypes.c_char_p),
        ("midi_input", ctypes.c_int32),
        ("midi_input_uid", ctypes.c_char_p),
        ("sample_rate", ctypes.c_int32),
        ("block_size", ctypes.c_int32),
        ("destination_id", ctypes.c_uint32),
    ]


class SonareLiveSessionStatus(CStruct):
    """Maps to SonareLiveSessionStatus."""

    _fields_ = [
        ("running", ctypes.c_int32),
        ("device_lost", ctypes.c_int32),
        ("rate_changed", ctypes.c_int32),
        ("sample_rate", ctypes.c_int),
        ("output_block_size", ctypes.c_int),
        ("input_block_size", ctypes.c_int),
        ("output_latency_ms", ctypes.c_double),
        ("input_latency_ms", ctypes.c_double),
        ("xrun_count", ctypes.c_uint64),
        ("input_overrun_frames", ctypes.c_uint64),
        ("input_underrun_frames", ctypes.c_uint64),
        ("dropped_midi_events", ctypes.c_uint64),
    ]


class SonareEngineCaptureStatus(CStruct):
    """Maps to SonareEngineCaptureStatus in sonare_c.h."""

    _fields_ = [
        ("captured_frames", ctypes.c_int64),
        ("armed", ctypes.c_int),
        ("punch_enabled", ctypes.c_int),
        ("source", ctypes.c_int),
        ("record_offset_samples", ctypes.c_int64),
        ("dropped_frames", ctypes.c_uint64),
    ]


class SonareEngineBounceOptions(CStruct):
    """Maps to SonareEngineBounceOptions in sonare_c.h."""

    _c_init_ = "sonare_engine_bounce_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("total_frames", ctypes.c_int64),
        ("block_size", ctypes.c_int),
        ("num_channels", ctypes.c_int),
        ("target_sample_rate", ctypes.c_int),
        ("source_sample_rate", ctypes.c_int),
        ("normalize_lufs", ctypes.c_int),
        ("target_lufs", ctypes.c_float),
        ("dither", ctypes.c_int),
        ("dither_bits", ctypes.c_int),
        ("dither_seed", ctypes.c_uint32),
    ]


class SonareEngineBounceResult(CStruct):
    """Maps to SonareEngineBounceResult in sonare_c.h."""

    _fields_ = [
        ("interleaved", ctypes.POINTER(ctypes.c_float)),
        ("sample_count", ctypes.c_size_t),
        ("frames", ctypes.c_int64),
        ("num_channels", ctypes.c_int),
        ("sample_rate", ctypes.c_int),
        ("integrated_lufs", ctypes.c_float),
        ("quantize_clipped_samples", ctypes.c_size_t),
        ("has_quantize_clipped_samples", ctypes.c_int),
    ]


class SonareEngineFreezeOptions(CStruct):
    """Maps to SonareEngineFreezeOptions in sonare_c.h."""

    _c_init_ = "sonare_engine_freeze_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("total_frames", ctypes.c_int64),
        ("block_size", ctypes.c_int),
        ("num_channels", ctypes.c_int),
        ("clip_id", ctypes.c_uint32),
        ("start_ppq", ctypes.c_double),
        ("gain", ctypes.c_float),
    ]


class SonareEngineFreezeResult(CStruct):
    """Maps to SonareEngineFreezeResult in sonare_c.h."""

    _fields_ = [
        ("clip_id", ctypes.c_uint32),
        ("frames", ctypes.c_int64),
        ("num_channels", ctypes.c_int),
    ]


class SonareEngineGraphNode(CStruct):
    """Maps to SonareEngineGraphNode in sonare_c.h."""

    _c_init_ = "sonare_engine_graph_node_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("id", ctypes.c_char * 64),
        ("type", ctypes.c_int),
        ("gain_db", ctypes.c_float),
        ("num_ports", ctypes.c_int),
    ]


class SonareEngineGraphConnection(CStruct):
    """Maps to SonareEngineGraphConnection in sonare_c.h."""

    _fields_ = [
        ("source_node", ctypes.c_char * 64),
        ("source_port", ctypes.c_int),
        ("dest_node", ctypes.c_char * 64),
        ("dest_port", ctypes.c_int),
        ("mix", ctypes.c_int),
    ]


class SonareEngineGraphParameterBinding(CStruct):
    """Maps to SonareEngineGraphParameterBinding in sonare_c.h."""

    _fields_ = [
        ("param_id", ctypes.c_uint32),
        ("node_id", ctypes.c_char * 64),
    ]


class SonareEngineGraphSpec(CStruct):
    """Maps to SonareEngineGraphSpec in sonare_c.h."""

    _fields_ = [
        ("nodes", ctypes.POINTER(SonareEngineGraphNode)),
        ("node_count", ctypes.c_size_t),
        ("connections", ctypes.POINTER(SonareEngineGraphConnection)),
        ("connection_count", ctypes.c_size_t),
        ("parameter_bindings", ctypes.POINTER(SonareEngineGraphParameterBinding)),
        ("parameter_binding_count", ctypes.c_size_t),
        ("input_node", ctypes.c_char * 64),
        ("output_node", ctypes.c_char * 64),
        ("num_channels", ctypes.c_int),
    ]


class SonareEngineRenderOfflineOptions(CStruct):
    """Maps to SonareEngineRenderOfflineOptions in sonare_c_types_engine.h."""

    _c_init_ = "sonare_engine_render_offline_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("finalize", ctypes.c_int32),
    ]


class SonareMixerAddStripOptions(CStruct):
    """Maps to SonareMixerAddStripOptions in sonare_c_mixing.h."""

    _c_init_ = "sonare_mixer_add_strip_options_init"

    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("enable_metering", ctypes.c_int32),
        ("measure_lufs", ctypes.c_int32),
        ("measure_true_peak", ctypes.c_int32),
        ("true_peak_oversample", ctypes.c_int32),
    ]
