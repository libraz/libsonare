# Catch2. Prefer a system install so configuring needs no network, matching how
# the root list finds Eigen; the fetch is the fallback for a host without one.
find_package(Catch2 3 QUIET)
if(NOT Catch2_FOUND)
  Include(FetchContent)
  FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.16.1
  )
  FetchContent_MakeAvailable(Catch2)
endif()

# Test executable
add_executable(sonare_tests
  test_main.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_args.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_argv_refusals.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_common.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_console.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_json.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_mastering_args.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_option_validation.cpp
  ${PROJECT_SOURCE_DIR}/tools/cli/sonare_cli_registry.cpp
  util/median_range_test.cpp
  util/peak_range_test.cpp
  util/math_utils_test.cpp
  util/sha256_test.cpp
  util/non_finite_sample_test.cpp
  util/numeric_overflow_guard_test.cpp
  util/time_map_test.cpp
  util/types_test.cpp
  util/lru_zero_capacity_test.cpp
  util/lru_cache_test.cpp
  util/parallel_for_test.cpp
  rt/tail_budget_test.cpp
  util/reflect_padding_equivalence_test.cpp
  util/base64_validation_test.cpp
  util/json_test.cpp
  util/number_format_test.cpp
  util/parameter_checks_test.cpp
  util/insertion_sort_test.cpp
  util/frame_count_range_test.cpp
  util/frame_test.cpp
  util/padding_test.cpp
  util/peak_test.cpp
  util/vector_normalize_test.cpp
  util/poly_features_test.cpp
  util/onset_backtrack_test.cpp
  util/chroma_cqt_test.cpp
  util/pitch_utilities_test.cpp
  util/plp_test.cpp
  util/iirt_test.cpp
  util/inverse_features_test.cpp
  util/zero_crossings_test.cpp
  util/weighting_test.cpp
  util/synthesis_test.cpp
  util/remix_test.cpp
  util/audio_ops_test.cpp
  util/mu_quantization_domain_test.cpp
  util/lpc_order_domain_test.cpp
  util/nnls_test.cpp
  core/harmonic_lookup_equivalence_test.cpp
  util/harmonic_test.cpp
  util/wavelet_test.cpp
  util/segment_test.cpp
  util/recurrence_width_domain_test.cpp
  util/viterbi_transition_equivalence_test.cpp
  util/sequence_test.cpp
  util/decompose_test.cpp
  util/reassigned_test.cpp
  util/validated_config_test.cpp
  util/zero_is_default_test.cpp
  util/error_classification_test.cpp
  core/convert_test.cpp
  core/window_test.cpp
  core/fft_test.cpp
  core/audio_io_test.cpp
  core/audio_io_header_domain_test.cpp
  core/audio_io_ffmpeg_test.cpp
  core/audio_test.cpp
  core/resample_test.cpp
  core/spectrum_test.cpp
  filters/mel_test.cpp
  filters/chroma_domain_test.cpp
  filters/chroma_test.cpp
  filters/dct_test.cpp
  filters/dct_dimension_domain_test.cpp
  filters/iir_test.cpp
  feature/duration_range_test.cpp
  feature/mel_spectrogram_test.cpp
  feature/chroma_test.cpp
  feature/nnls_chroma_pitch_domain_test.cpp
  feature/nnls_chroma_test.cpp
  feature/spectral_test.cpp
  feature/onset_test.cpp
  feature/onset_shift_test.cpp
  feature/pitch_test.cpp
  feature/pyin_voicing_contract_test.cpp
  feature/cqt_test.cpp
  feature/vqt_test.cpp
  effects/hpss_test.cpp
  effects/time_stretch_test.cpp
  effects/spectral_edit_test.cpp
  effects/resynthesis_hop_test.cpp
  effects/pitch_shift_test.cpp
  effects/phase_vocoder_test.cpp
  effects/phase_vocoder_synthesis_test.cpp
  effects/formant_warp_test.cpp
  effects/normalize_test.cpp
  effects/silence_boundaries_test.cpp
  effects/fx_reachability_test.cpp
  analysis/key_profiles_test.cpp
  analysis/chord_templates_test.cpp
  analysis/chord_hmm_test.cpp
  analysis/acoustic_analyzer_test.cpp
  analysis/frame_energy_allocation_test.cpp
  analysis/bpm_analyzer_test.cpp
  analysis/key_analyzer_test.cpp
  analysis/key_auto_sweep_golden_test.cpp
  analysis/key_front_end_test.cpp
  analysis/key_synthetic_matrix_test.cpp
  analysis/onset_analyzer_test.cpp
  analysis/event_time_refinement_test.cpp
  analysis/dynamics_analyzer_test.cpp
  analysis/beat_analyzer_test.cpp
  analysis/beat_event_time_test.cpp
  analysis/tempo_curve_test.cpp
  analysis/tempo_curve_outlier_test.cpp
  analysis/meter_analyzer_test.cpp
  analysis/downbeat_analyzer_test.cpp
  analysis/downbeat_outlier_test.cpp
  analysis/downbeat_phase_test.cpp
  analysis/chord_analyzer_test.cpp
  analysis/chord_synthetic_matrix_test.cpp
  analysis/chord_beat_span_test.cpp
  analysis/chord_one_answer_test.cpp
  analysis/progression_patterns_test.cpp
  analysis/boundary_detector_test.cpp
  metering/meter_basic_test.cpp
  metering/crest_factor_silence_test.cpp
  analysis/rhythm_analyzer_test.cpp
  analysis/timbre_analyzer_test.cpp
  analysis/timbre_tile_test.cpp
  analysis/analysis_rate_test.cpp
  analysis/melody_analyzer_test.cpp
  analysis/section_analyzer_test.cpp
  analysis/section_structure_test.cpp
  analysis/spectrogram_reuse_test.cpp
  analysis/music_analyzer_test.cpp
  analysis/music_analyzer_rate_test.cpp
  analysis/analysis_tuning_test.cpp
  editing/percussive_event_test.cpp
  editing/event_render_domain_test.cpp
  editing/polyphonic_f0_test.cpp
  editing/polyphonic_inharmonicity_test.cpp
  editing/polyphonic_mask_test.cpp
  editing/polyphonic_shared_bins_test.cpp
  streaming/stream_analyzer_core_test.cpp
  streaming/stream_analyzer_quantized_test.cpp
  streaming/stream_analyzer_integration_test.cpp
  streaming/stream_analyzer_long_chord_test.cpp
  rt/adaa2_test.cpp
  rt/nonlinearities_test.cpp
  rt/biquad_design_test.cpp
  rt/one_pole_helpers_test.cpp
  rt/biquad_state_non_finite_recovery_test.cpp
  rt/k_weighting_freq_response_test.cpp
  rt/spsc_queue_test.cpp
  rt/partitioned_convolver_test.cpp
  rt/polyphase_fir_identity_test.cpp
  rt/true_peak_filter_test.cpp
  rt/rt_publisher_test.cpp
  rt/seqlock_cell_test.cpp
  rt/overflow_counter_test.cpp
  rt/open_end_radiation_test.cpp
  automation/automation_test.cpp
  automation/lane_identity_test.cpp
  analysis/beat_accent_meter_identity_test.cpp
  api/codec_tags_encode_test.cpp
  api/engine_midi_cc_bindings_test.cpp
  api/error_reason_test.cpp
  api/istft_test.cpp
  api/live_session_test.cpp
  api/meter_beats_test.cpp
  api/readers_devices_layout_test.cpp
  core/audio_encode_test.cpp
  core/audio_tags_test.cpp
  engine/live_driver_slot_test.cpp
  engine/midi_capture_tap_test.cpp
  engine/midi_cc_consume_test.cpp
  host/live_ring_test.cpp
  transport/seconds_to_ppq_test.cpp
  util/error_reason_test.cpp
  engine/boundary_splitter_test.cpp
  engine/capture_test.cpp
  engine/clip_player_test.cpp
  engine/clip_fade_bounds_test.cpp
  engine/clip_fade_reference_test.cpp
  engine/metronome_test.cpp
  engine/channel_delay_test.cpp
  engine/sample_rate_contract_test.cpp
  engine/realtime_engine_test.cpp
  engine/realtime_engine_concurrency_test.cpp
  engine/telemetry_test.cpp
  engine/tempo_sync_test.cpp
  transport/marker_test.cpp
  transport/musical_time_domain_test.cpp
  transport/transport_test.cpp
  api/quick_test.cpp
  api/core_common_fill_test.cpp
  api/sonare_c_core_test.cpp
  api/max_block_size_getter_test.cpp
  api/surface_core_test.cpp
  api/surface_analysis_test.cpp
  api/surface_effects_test.cpp
  api/surface_mastering_test.cpp
  api/surface_engine_test.cpp
  api/surface_project_test.cpp
  api/sonare_c_project_timeline_test.cpp
  api/sonare_c_music_test.cpp
  api/sonare_c_mastering_test.cpp
  api/metadata_and_midi_loss_test.cpp
  api/feature_off_errors_test.cpp
  api/sonare_c_mastering_streaming_test.cpp
  api/sonare_c_mastering_repair_test.cpp
  api/sonare_c_mastering_repair_detect_test.cpp
  api/sonare_c_features_metering_test.cpp
  api/sonare_c_abi_version_test.cpp
  api/sonare_c_engine_contract_test.cpp
  api/sonare_c_engine_automation_test.cpp
  api/sonare_c_engine_bounce_test.cpp
  api/sonare_c_engine_strip_test.cpp
  api/sonare_c_engine_midi_test.cpp
  api/sonare_c_engine_voice_test.cpp
  api/sonare_c_engine_articulation_test.cpp
  api/sonare_c_engine_controller_test.cpp
  api/sonare_c_engine_core_refusal_test.cpp
  api/sonare_c_engine_mixing_refusal_test.cpp
  api/sonare_c_engine_render_midi_refusal_test.cpp
  api/struct_extent_test.cpp
  api/struct_extent_engine_test.cpp
  api/struct_extent_core_test.cpp
  api/v20_compat_c_mastering_test.cpp
  api/v20_compat_core_feature_test.cpp
  api/v20_compat_c_engine_test.cpp
  api/v20_compat_c_other_test.cpp
  api/sonare_c_daw_refusal_test.cpp
  api/sonare_c_mixing_features_test.cpp
  api/sonare_c_features_extra_test.cpp
  api/sonare_c_effects_extra_test.cpp
  api/c_refusal_subjects_test.cpp
  api/numeric_domain_rows_analysis_test.cpp
  api/numeric_domain_rows_effects_test.cpp
  api/numeric_domain_rows_instruments_test.cpp
  api/numeric_domain_rows_mastering_test.cpp
  api/numeric_domain_rows_project_test.cpp
  api/numeric_domain_rows_test.cpp
  api/c_bare_refusal_acoustic_test.cpp
  api/c_bare_refusal_compat_test.cpp
  api/c_bare_refusal_editing_test.cpp
  api/c_bare_refusal_effects_test.cpp
  api/c_bare_refusal_mastering_repair_test.cpp
  api/c_bare_refusal_mastering_streaming_test.cpp
  api/c_bare_refusal_retune_test.cpp
  api/c_bare_refusal_voice_changer_test.cpp
  api/c_entry_refusal_names_test.cpp
  api/c_header_order_editing_test.cpp
  api/c_header_order_effects_test.cpp
  api/c_header_order_features_test.cpp
  api/c_header_order_mastering_test.cpp
  api/sonare_c_dsp_entries_test.cpp
  api/sonare_c_refusal_entry_test.cpp
  api/sonare_c_repair_config_root_test.cpp
  api/sonare_c_note_objects_test.cpp
  api/sonare_c_auto_tune_test.cpp
  api/sonare_c_vocal_edit_test.cpp
  api/sonare_c_free_state_test.cpp
  api/sonare_c_create_contract_test.cpp
  api/sonare_c_note_split_merge_test.cpp
  api/sonare_c_note_targets_test.cpp
  api/sonare_c_polyphony_test.cpp
  api/sonare_c_percussive_events_test.cpp
  api/sonare_c_transcribe_test.cpp
  api/sonare_c_metering_extra_test.cpp
  conformance/core_validation_refusals_test.cpp
  conformance/master_meter_conformance_test.cpp
  conformance/public_input_conformance_test.cpp
  conformance/result_null_means_test.cpp
  conformance/wasm_float_saturation_test.cpp
  librosa/convert_test.cpp
  librosa/mel_test.cpp
  librosa/mfcc_test.cpp
  librosa/onset_test.cpp
  librosa/tempo_test.cpp
  librosa/beat_test.cpp
  librosa/high_level/bpm_parity_test.cpp
  librosa/high_level/beat_tracking_test.cpp
  librosa/stft_test.cpp
  librosa/power_to_db_test.cpp
  librosa/zcr_test.cpp
  librosa/spectral_test.cpp
  librosa/chroma_test.cpp
  librosa/cqt_test.cpp
  librosa/pitch_test.cpp
  librosa/hpss_test.cpp
  librosa/db_convert_test.cpp
  librosa/frames_samples_test.cpp
  librosa/magphase_test.cpp
  librosa/preemphasis_test.cpp
  librosa/silence_test.cpp
  librosa/tempogram_test.cpp
  librosa/poly_features_test.cpp
  librosa/tonnetz_test.cpp
  librosa/pcen_test.cpp
  librosa/pitch_utilities_test.cpp
  librosa/zero_crossings_test.cpp
  librosa/weighting_test.cpp
  librosa/remix_test.cpp
  librosa/audio_ops_test.cpp
  librosa/nnls_test.cpp
  librosa/harmonic_test.cpp
  librosa/wavelet_filters_test.cpp
  librosa/segment_test.cpp
  librosa/sequence_test.cpp
  librosa/decompose_test.cpp
  librosa/reassigned_test.cpp
)

target_link_libraries(sonare_tests PRIVATE sonare_engine Catch2::Catch2WithMain)
target_compile_options(sonare_tests PRIVATE ${SONARE_WARNING_FLAGS})
target_include_directories(sonare_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include
                                                ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tools)
# Absolute source root for tests that scan the tree; __FILE__ is relative on some generators.
target_compile_definitions(sonare_tests PRIVATE SONARE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")

# The C engine MIDI contract tests remain part of the no-arrangement matrix and
# compare their C ABI results with the pure UMP constructors.  BUILD_ARRANGEMENT
# normally supplies those constructors through sonare_midi; keep the small,
# dependency-free implementation in the test executable when that target is
# intentionally absent.
if(NOT BUILD_ARRANGEMENT)
  target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/midi/ump.cpp)
endif()

if(SONARE_ENABLE_OPTIONAL_FIXTURE_TESTS)
  target_sources(sonare_tests PRIVATE
    analysis/acoustic_dataset_test.cpp
    analysis/music_dataset_test.cpp
  )
endif()

if(BUILD_MASTERING)
  target_sources(sonare_tests PRIVATE
    mastering/dynamics/compressor_test.cpp
    mastering/dynamics/config_domain_test.cpp
    mastering/dynamics/gate_test.cpp
    mastering/dynamics/parallel_comp_test.cpp
    mastering/dynamics/sidechain_router_test.cpp
    mastering/eq/dynamic_eq_detector_delay_test.cpp
    mastering/eq/dynamic_eq_capacity_test.cpp
    mastering/eq/dynamic_detector_shared_test.cpp
    mastering/eq/tilt_test.cpp
    mastering/final/dither_noise_shaping_rate_test.cpp
    mastering/maximizer/true_peak_limiter_test.cpp
    mastering/saturation/amp_sim_test.cpp
    mastering/saturation/bitcrusher_test.cpp
    mastering/saturation/config_domain_test.cpp
    mastering/saturation/exciter_test.cpp
    mastering/saturation/transformer_test.cpp
    mastering/saturation/tape_tail_test.cpp
    mastering/saturation/idle_source_tail_test.cpp
    mastering/spectral/air_band_test.cpp
    mastering/spectral/prepare_domain_test.cpp
    mastering/stereo/imager_test.cpp
    mastering/transient_gain_reduction_test.cpp
    mastering/assistant_defect_profile_test.cpp
    mastering/assistant_test.cpp
    mastering/band_state_non_finite_recovery_test.cpp
    mastering/chain_test.cpp
    mastering/chain_overrides_keys_test.cpp
    mastering/chain_latency_test.cpp
    mastering/common_test.cpp
    mastering/mastering_ab_match_test.cpp
    mastering/mastering_metrics_test.cpp
    mastering/mastering_state_non_finite_recovery_test.cpp
    mastering/repair_metrics_test.cpp
    mastering/property_test.cpp
    mastering/preset_test.cpp
    mastering/dynamics_compressor_limiter_test.cpp
    mastering/dynamics_expander_gate_test.cpp
    mastering/dynamics_processors_test.cpp
    mastering/dynamics_config_finite_test.cpp
    mastering/dynamics_rt_safe_test.cpp
    mastering/dynamics_state_non_finite_recovery_test.cpp
    mastering/eq_golden_test.cpp
    mastering/eq_parametric_test.cpp
    mastering/eq_processor_test.cpp
    mastering/eq_spectrum_test.cpp
    mastering/eq_phase_test.cpp
    mastering/eq_specialized_test.cpp
    mastering/eq_dynamic_detail_test.cpp
    mastering/eq_non_finite_recovery_test.cpp
    mastering/final_test.cpp
    mastering/golden_hash_test.cpp
    mastering/hysteresis_relaxation_test.cpp
    mastering/hysteresis_ja_reference_test.cpp
    mastering/hysteresis_ja_physical_test.cpp
    mastering/amp_sim_test.cpp
    mastering/insert_channel_state_test.cpp
    mastering/insert_factory_extra_test.cpp
    mastering/insert_latency_alignment_test.cpp
    mastering/insert_param_metadata_test.cpp
    mastering/insert_param_refusal_key_test.cpp
    effects/lofi_hold_test.cpp
    mastering/loudness_ceiling_test.cpp
    mastering/match_test.cpp
    mastering/maximizer_test.cpp
    mastering/streaming_loudness_gain_test.cpp
    mastering/result_schema_paths_test.cpp
    mastering/non_finite_substitution_count_test.cpp
    mastering/multiband_test.cpp
    mastering/offline_runner_blocking_test.cpp
    mastering/param_wiring_test.cpp
    mastering/config_zero_init_test.cpp
    mastering/repair_test.cpp
    mastering/denoise_streaming_test.cpp
    mastering/repair_stereo_denoise_test.cpp
    mastering/named_processor_stereo_repair_test.cpp
    mastering/repair_stereo_impulse_test.cpp
    mastering/repair_stereo_hum_test.cpp
    mastering/repair_session_test.cpp
    mastering/repair_session_changes_test.cpp
    mastering/pair_stereo_test.cpp
    api/mastering_pair_stereo_test.cpp
    mastering/repair_insert_test.cpp
    mastering/dereverb_room_test.cpp
    mastering/saturation_test.cpp
    mastering/pedal_test.cpp
    mastering/saturation_state_non_finite_recovery_test.cpp
    mastering/set_parameter_test.cpp
    mastering/tape_oversample_test.cpp
    mastering/true_peak_limiter_block_invariance_test.cpp
    mastering/spectral_test.cpp
    mastering/stereo_test.cpp
    mastering/stereo_delay_resume_test.cpp
    mastering/streaming_flush_tail_test.cpp
    mastering/stft_stream_test.cpp
    mastering/limiter_ratio_test.cpp
    mastering/amp_cab_models_test.cpp
  )
  if(NOT BUILD_MIXING)
    target_link_libraries(sonare_tests PRIVATE sonare_mastering)
  endif()
  target_sources(sonare_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_apply.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_chain.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_dynamics.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_eq.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_preset.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_repair.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mastering_streaming.cpp
  )
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_MASTERING=1)
  if(BUILD_FX)
    target_sources(sonare_tests PRIVATE mastering/gs_efx_insert_test.cpp)
  endif()
  if(SONARE_ENABLE_OPTIONAL_FIXTURE_TESTS)
    target_sources(sonare_tests PRIVATE mastering/ebu_r128_compliance_test.cpp)
  endif()
endif()

if(BUILD_MASTERING AND BUILD_MIXING)
  target_sources(sonare_tests PRIVATE mastering/multiband_saturation_config_alloc_test.cpp
                                      mastering/memory_bound_test.cpp)
endif()

# Reads scenes, projects and insert parameters through their internal loaders.
if(BUILD_ARRANGEMENT AND BUILD_MASTERING AND BUILD_MIXING)
  target_sources(sonare_tests PRIVATE api/v20_compat_core_doc_test.cpp)
endif()

if(BUILD_MIXING)
  target_sources(sonare_tests PRIVATE
    engine/meter_telemetry_test.cpp
    engine/meter_telemetry_nonfinite_test.cpp
    engine/scope_telemetry_test.cpp
    engine/mixing_runtime_test.cpp
    engine/monitor_runtime_test.cpp
    engine/track_mixer_test.cpp
    engine/track_lane_width_send_test.cpp
    engine/live_input_track_test.cpp
    api/engine_input_track_test.cpp
    engine/track_mixer_concurrency_test.cpp
    engine/track_mixer_routing_test.cpp
    mixing/downmix_test.cpp
    mixing/golden_hash_test.cpp
    mixing/insert_automation_c_api_test.cpp
    mixing/insert_automation_realtime_test.cpp
    mixing/insert_automation_final_values_test.cpp
    mixing/mixing_meter_panner_capi_test.cpp
    mixing/mixing_automation_scene_test.cpp
    mixing/mixing_channel_strip_test.cpp
    mixing/mixing_wide_send_test.cpp
    mixing/mixing_bus_control_test.cpp
    mixing/mixing_meter_lufs_integration_test.cpp
    mixing/no_alloc_allocators.cpp
    mixing/no_alloc_engine_mixing_test.cpp
    mixing/pan_law_test.cpp
    mixing/strip_prepared_width_test.cpp
    mixing/surround_panner_test.cpp
    mixing/no_alloc_mastering_eq_test.cpp
    mixing/no_alloc_mastering_dynamics_test.cpp
    mixing/no_alloc_insert_factory_test.cpp
    mixing/no_alloc_voice_reverb_test.cpp
    mixing/routing_latency_test.cpp
    mixing/routing_scene_test.cpp
    mixing/routing_capi_test.cpp
    mixing/routing_arrival_plan_test.cpp
    mixing/routing_tail_test.cpp
    mixing/automation_staging_test.cpp
  )
  target_sources(sonare_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_mixing.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/mixing_assistant.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/mixing_graph.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/mixing_mixer.cpp
    ${PROJECT_SOURCE_DIR}/src/c_api/mixing_strip.cpp
  )
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_MIXING=1)
  target_sources(sonare_tests PRIVATE
    engine/sidechain_check_test.cpp
    engine/master_strip_default_test.cpp
    engine/lane_gate_test.cpp
  )
  # The plate reverb and the stereo delay these drive are FX inserts.
  if(BUILD_FX)
    target_sources(sonare_tests PRIVATE
      engine/processor_reset_test.cpp
      engine/engine_tail_test.cpp
    )
  endif()
endif()

if(BUILD_MIXING_ASSISTANT)
  target_sources(sonare_tests PRIVATE
    mixing/assistant/assistant_golden_test.cpp
    mixing/assistant/decide_balance_test.cpp
    mixing/assistant/decide_dynamics_test.cpp
    mixing/assistant/decide_eq_test.cpp
    mixing/assistant/decide_image_test.cpp
    mixing/assistant/decide_structure_test.cpp
    mixing/assistant/gain_staging_test.cpp
    mixing/assistant/image_occupancy_test.cpp
    mixing/assistant/masking_test.cpp
    mixing/assistant/masking_outlier_reference_test.cpp
    mixing/assistant/mix_eval_test.cpp
    mixing/assistant/phase_alignment_test.cpp
    mixing/assistant/phase_alignment_outlier_test.cpp
    mixing/assistant/rt_boundary_test.cpp
    mixing/assistant/scene_delta_test.cpp
    mixing/assistant/source_classifier_test.cpp
    mixing/assistant/suggester_test.cpp
    mixing/assistant/track_profile_test.cpp
  )
  target_link_libraries(sonare_tests PRIVATE sonare_mixing_assistant)
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_MIXING_ASSISTANT=1)
endif()

if(BUILD_GRAPH)
  target_sources(sonare_tests PRIVATE
    engine/graph_runtime_test.cpp
    engine/sysex_seqlock_test.cpp
    graph/graph_mutation_contract_test.cpp
    graph/graph_test.cpp
  )
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_GRAPH=1)
endif()

target_sources(sonare_tests PRIVATE midi/gs_efx_audio_processor_test.cpp)
target_link_libraries(sonare_tests PRIVATE sonare_gs_efx)
if(BUILD_FX)
  target_sources(sonare_tests PRIVATE midi/gs_classic_audio_tail_test.cpp)
  target_sources(sonare_tests PRIVATE effects/creative_fx_test.cpp)
  target_sources(sonare_tests PRIVATE effects/dc_blocker_pole_test.cpp)
  target_sources(sonare_tests PRIVATE effects/pitch_shifter_non_finite_test.cpp)
  target_sources(sonare_tests PRIVATE effects/stereo_delay_smoothing_test.cpp)
  target_sources(sonare_tests PRIVATE effects/stereo_delay_feedback_sign_test.cpp)
  target_sources(sonare_tests PRIVATE effects/ensemble_test.cpp)
  target_sources(sonare_tests PRIVATE effects/fdn_reverb_test.cpp)
  target_sources(sonare_tests PRIVATE effects/reverb_tail_test.cpp)
  target_sources(sonare_tests PRIVATE effects/dattorro_modulation_test.cpp)
  target_sources(sonare_tests PRIVATE effects/dattorro_tap_delay_test.cpp)
  target_sources(sonare_tests PRIVATE effects/modulation_inserts_test.cpp)
  target_sources(sonare_tests PRIVATE effects/effects_state_non_finite_recovery_test.cpp)
  target_sources(sonare_tests PRIVATE effects/insert_bit_identity_test.cpp)
  target_sources(sonare_tests PRIVATE effects/insert_sample_rate_test.cpp)
  target_sources(sonare_tests PRIVATE effects/phaser_structure_test.cpp)
  target_sources(sonare_tests PRIVATE effects/rotary_structure_test.cpp)
  target_sources(sonare_tests PRIVATE effects/modulated_delay_structure_test.cpp)
  target_sources(sonare_tests PRIVATE effects/delay_damping_test.cpp)
  target_sources(sonare_tests PRIVATE effects/pitch_window_test.cpp)
  target_sources(sonare_tests PRIVATE effects/modulation_phase_feedback_test.cpp)
  target_sources(sonare_tests PRIVATE effects/ensemble_deviation_test.cpp)
  target_sources(sonare_tests PRIVATE effects/rotary_speed_test.cpp)
  target_sources(sonare_tests PRIVATE effects/stereo_delay_taps_test.cpp)
  target_sources(sonare_tests PRIVATE effects/pitch_shift_voices_test.cpp)
  target_sources(sonare_tests PRIVATE effects/reverb_character_test.cpp)
  target_sources(sonare_tests PRIVATE effects/gs_efx_rt_parameters_test.cpp)
  target_sources(sonare_tests PRIVATE effects/lofi_extras_test.cpp)
  target_sources(sonare_tests PRIVATE effects/auto_wah_modes_test.cpp)
  target_sources(sonare_tests PRIVATE
    effects/delay/stereo_delay_test.cpp
    effects/filter/vowel_filter_test.cpp
    effects/modulation/auto_wah_test.cpp
    effects/modulation/chorus_test.cpp
    effects/modulation/flanger_test.cpp
    effects/modulation/phaser_test.cpp
    effects/modulation/rotary_test.cpp
    effects/modulation/wah_test.cpp
    effects/modulation/pitch_shifter_test.cpp
    effects/modulation/ring_modulator_test.cpp
    effects/reverb/convolution_reverb_test.cpp
    effects/reverb/dattorro_reverb_test.cpp
  )
  target_sources(sonare_tests PRIVATE effects/modulator_shapes_test.cpp)
  target_sources(sonare_tests PRIVATE effects/mod_delay_interp_test.cpp)
  target_sources(sonare_tests PRIVATE effects/rotary_model_test.cpp)
  target_sources(sonare_tests PRIVATE effects/vowel_filter_test.cpp)
  target_sources(sonare_tests PRIVATE effects/binaural_panner_test.cpp)
  if(NOT BUILD_MASTERING)
    target_link_libraries(sonare_tests PRIVATE sonare_fx)
  endif()
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_FX=1)
endif()

if(BUILD_ACOUSTIC_SIM)
  target_sources(sonare_tests PRIVATE
    acoustic/room_types_test.cpp
    acoustic/material_test.cpp
    acoustic/room_model_test.cpp
    acoustic/image_source_test.cpp
    acoustic/rir_plan_length_test.cpp
    acoustic/late_reverb_test.cpp
    acoustic/room_modes_test.cpp
    acoustic/rir_synthesizer_test.cpp
    acoustic/rir_robustness_test.cpp
    acoustic/room_estimator_test.cpp
  )
  if(BUILD_FX)
    # The room-character morph and the geometry-driven room reverb live in
    # sonare_fx but need the acoustic module.
    target_sources(sonare_tests PRIVATE
      effects/room_morph_test.cpp
      effects/room_mono_regression_test.cpp
      effects/room_reverb_test.cpp
      effects/acoustic/room_morph_test.cpp
      effects/reverb/room_reverb_test.cpp
    )
    target_sources(sonare_tests PRIVATE
      api/sonare_c_acoustic_test.cpp
      api/sonare_c_acoustic_free_state_test.cpp
      ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_acoustic.cpp
    )
  endif()
  if(SONARE_ENABLE_OPTIONAL_FIXTURE_TESTS)
    # Cross-engine ISM oracle vs a pyroomacoustics-generated golden; SKIPs when
    # the fixture is absent (see room_sim/gen_ism_golden.py).
    target_sources(sonare_tests PRIVATE acoustic/ism_golden_test.cpp)
  endif()
  target_link_libraries(sonare_tests PRIVATE sonare_acoustic)
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_ACOUSTIC_SIM=1)
endif()

if(BUILD_PITCH_EDITOR)
  if(BUILD_MIXING)
    target_sources(sonare_tests PRIVATE editing/vocal_assembly_alloc_test.cpp)
  endif()
  target_sources(sonare_tests PRIVATE editing/note_model_test.cpp
                                      editing/vocal_origin_test.cpp
                                      editing/vocal_pitch_plan_test.cpp
                                      editing/vocal_state_test.cpp
                                      editing/vocal_state_codec_test.cpp
                                      editing/vocal_renderer_test.cpp
                                      editing/vocal_render_range_test.cpp
                                      editing/vocal_renderer_contract_test.cpp
                                      editing/vocal_analysis_test.cpp
                                      editing/note_transcriber_test.cpp
                                      editing/note_state_decoder_test.cpp
                                      editing/note_transcriber_piano_test.cpp
                                      editing/note_pitch_curve_test.cpp
                                      editing/pitch_editor_test.cpp
                                      editing/polyphonic_notes_test.cpp
                                      editing/polyphonic_render_test.cpp
                                      editing/polyphonic_edit_test.cpp
                                      editing/polyphonic_separation_test.cpp)
  if(NOT BUILD_VOICE_CHANGER)
    target_link_libraries(sonare_tests PRIVATE sonare_pitch_editor)
  endif()
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_PITCH_EDITOR=1)
endif()

# The realtime engine C API (the api/sonare_c_engine_*_test.cpp units are
# compiled unconditionally above) has no BUILD_VOICE_CHANGER dependency --
# each translation unit self-guards its optional features (SONARE_WITH_
# ARRANGEMENT/MIXING/GRAPH/MASTERING/PITCH_EDITOR) and falls back to a stub
# otherwise. sonare_engine is already linked unconditionally above, so compile
# these TUs unconditionally too instead of coupling them to voice-changer.
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_daw.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_polyphony.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_midi.cpp)
target_sources(sonare_tests PRIVATE
               ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_controller.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_clips.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_mixing.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_capture.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_render.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_engine_timeline.cpp)

# Keep the public retune and voice-changer ABIs linked when the feature is
# disabled, so the API tests can exercise their NOT_SUPPORTED stubs.
target_sources(sonare_tests PRIVATE
               ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_streaming_retune.cpp)
target_sources(sonare_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_voice_changer.cpp)

if(BUILD_VOICE_CHANGER)
  target_sources(sonare_tests PRIVATE
    editing/voice_changer_retune_formant_test.cpp
    editing/voice_changer_formant_mode_test.cpp
    editing/voice_changer_realtime_core_test.cpp
    editing/voice_changer_preset_capi_test.cpp
    editing/voice_changer_realtime_dsp_test.cpp
    editing/voice_changer_limiter_json_test.cpp
    editing/voice_changer_insert_test.cpp
    editing/voice_quality_harness_test.cpp
    editing/voice_f0_tracker_test.cpp
    editing/voice_psola_test.cpp
    editing/voice_pitch_target_test.cpp
    editing/voice_vocoder_test.cpp
    editing/voice_character_test.cpp
    editing/voice_space_test.cpp
    editing/voice_transform_quality_test.cpp
    api/sonare_c_voice_transform_test.cpp
    ${PROJECT_SOURCE_DIR}/tools/voicelab/synthetic_voice.cpp
    ${PROJECT_SOURCE_DIR}/tools/voicelab/metrics.cpp
  )
  target_link_libraries(sonare_tests PRIVATE sonare_voice_changer)
  target_compile_definitions(sonare_tests PRIVATE
    SONARE_WITH_PITCH_EDITOR=1
    SONARE_WITH_VOICE_CHANGER=1
  )
endif()

# The playback C ABI source is compiled into the test binary unconditionally,
# like sonare_shared, so a BUILD_PLAYBACK=OFF build runs its stubs.
target_sources(sonare_tests PRIVATE
  api/sonare_c_playback_test.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_playback.cpp
)

if(BUILD_PLAYBACK)
  target_sources(sonare_tests PRIVATE
    playback/binaural_test.cpp
    playback/binaural_prepare_domain_test.cpp
    playback/default_hrtf_test.cpp
    playback/hrtf_set_test.cpp
    playback/layout_convert_test.cpp
    playback/loudness_meter_test.cpp
    playback/night_mode_test.cpp
    playback/no_alloc_playback_test.cpp
    playback/renderer_config_test.cpp
    playback/renderer_latency_test.cpp
    playback/renderer_layout_switch_test.cpp
    playback/renderer_matrix_test.cpp
    playback/sample_rate_test.cpp
    playback/speaker_stage_test.cpp
    playback/upmix_test.cpp
    playback/decay_horizon_test.cpp
  )
  target_link_libraries(sonare_tests PRIVATE sonare_playback)
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_PLAYBACK=1)
endif()

# The headless-project C ABI sources are compiled into the test binary so the
# parity test drives the real C surface. Like sonare_shared, they compile even
# with BUILD_ARRANGEMENT off, where each entry point returns its stub.
target_sources(sonare_tests PRIVATE
  ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_project.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_bounce.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_bounce_mixer.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_bounce_stems.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/synth_catalog.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_core.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_timeline.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_edit_track.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_edit_clip.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_vocal_edit.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_external_stems.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_midi.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_mir.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_part_rig.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_tempo.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_instruments.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_transcribe.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_assist.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/project_sound_font.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/sonare_c_sample_bank.cpp
  ${PROJECT_SOURCE_DIR}/src/c_api/sample_bank_binding.cpp
  # Compiled on every platform: without SONARE_WITH_LIVE_DEVICES its entries refuse.
  ${PROJECT_SOURCE_DIR}/src/c_api/live_session.cpp
)

if(BUILD_ARRANGEMENT)
  target_sources(sonare_tests PRIVATE
    editing/polyphonic_f0_eval_test.cpp
    engine/offline_bounce_golden_test.cpp
    arrangement/edit_model_test.cpp
    arrangement/arrangement_end_ppq_test.cpp
    arrangement/destination_instrument_test.cpp
    arrangement/relink_command_test.cpp
    arrangement/scene_presence_test.cpp
    api/automation_target_kind_names_test.cpp
    api/project_auto_tempo_result_test.cpp
    api/project_bounce_additions_test.cpp
    api/project_effective_timeline_test.cpp
    api/project_readers_test.cpp
    api/project_tempo_test.cpp
    api/project_writers_test.cpp
    api/struct_extent_project_test.cpp
    midi/offline_tail_test.cpp
    mir/auto_tempo_meter_test.cpp
    mir/auto_tempo_phase_test.cpp
    serialize/project_v7_additions_test.cpp
    transport/effective_timeline_test.cpp
    arrangement/vocal_sidecar_lifecycle_test.cpp
    arrangement/c_abi_vocal_project_test.cpp
    arrangement/external_stems_test.cpp
    arrangement/edit_command_history_test.cpp
    arrangement/edit_compiler_golden_test.cpp
    arrangement/timeline_apply_test.cpp
    arrangement/edit_compiler_pan_law_test.cpp
    arrangement/shared_strip_midi_controls_test.cpp
    arrangement/c_abi_edit_ops_test.cpp
    midi/midi_ump_test.cpp
    midi/control_value_test.cpp
    midi/channel_voice_decode_test.cpp
    midi/per_note_state_test.cpp
    midi/midi2_invariance_test.cpp
    midi/midi2_resolution_a_test.cpp
    midi/midi2_resolution_b_test.cpp
    midi/midi2_resolution_c_test.cpp
    midi/midi1_control_golden_test.cpp
    midi/builtin_synth_test.cpp
    midi/native_synth_test.cpp
    midi/synth/native_synth_voice_test.cpp
    midi/native_synth_live_params_test.cpp
    midi/native_synth_rig_test.cpp
    midi/native_synth_gsfx_test.cpp
    midi/native_synth_gs_part_test.cpp
    midi/gs_tail_bounce_test.cpp
    midi/part_rig_test.cpp
    midi/render_path_record_test.cpp
    midi/retrigger_test.cpp
    midi/gm_program_golden_test.cpp
    midi/excitation_axis_test.cpp
    midi/controller_profile_test.cpp
    midi/mpe_zones_test.cpp
    midi/mpe_native_synth_test.cpp
    midi/mpe_ignored_profile_test.cpp
    midi/mpe_member_reset_test.cpp
    midi/waveguide_bend_range_test.cpp
    midi/articulation_legato_test.cpp
    midi/filter_models_test.cpp
    midi/mod_matrix_test.cpp
    midi/fm_voice_test.cpp
    midi/ks_voice_test.cpp
    midi/harpsichord_voice_test.cpp
    midi/sample_voice_test.cpp
    midi/layered_instrument_test.cpp
    midi/string_loop_test.cpp
    midi/acoustic_tube_test.cpp
    midi/valve_coupling_test.cpp
    midi/singing_voice_test.cpp
    midi/singing_passivity_test.cpp
    midi/singing_pitch_compensation_test.cpp
    ${PROJECT_SOURCE_DIR}/tools/singing/pitch_fit.cpp
    midi/loop_loss_law_test.cpp
    midi/wind_rate_law_test.cpp
    midi/modal_voice_test.cpp
    midi/percussion_voice_test.cpp
    midi/piano_voice_test.cpp
    midi/pipe_organ_voice_test.cpp
    midi/bowed_string_voice_test.cpp
    midi/bowed_string_probe_test.cpp
    midi/bowed_string_onset_test.cpp
    midi/bowed_string_body_test.cpp
    midi/bowed_string_force_window_test.cpp
    midi/reed_voice_test.cpp
    midi/free_reed_voice_test.cpp
    midi/brass_voice_test.cpp
    midi/flute_voice_test.cpp
    midi/new_engines_voice_test.cpp
    midi/patch_sections_test.cpp
    midi/voice_polish_test.cpp
    midi/synth_toolkit_test.cpp
    midi/sf2_file_test.cpp
    midi/sf2_player_test.cpp
    midi/sf2_fidelity_test.cpp
    midi/sf2_effects_test.cpp
    midi/gm_rig_binding_test.cpp
    midi/sf2_gs_layer_test.cpp
    midi/gs_address_table_test.cpp
    midi/gs_audibility_test.cpp
    midi/gs_drum_setup_test.cpp
    midi/gs_drum_send_test.cpp
    midi/gs_assign_mode_test.cpp
    midi/gs_mono_poly_test.cpp
    midi/gs_address_census_test.cpp
    midi/gs_master_eq_test.cpp
    midi/gs_master_params_test.cpp
    midi/gs_key_range_test.cpp
    midi/gs_velocity_sense_test.cpp
    midi/gs_rx_channel_test.cpp
    midi/gs_scale_tuning_test.cpp
    midi/gs_mod_cutoff_test.cpp
    midi/gs_mod_lfo_rate_test.cpp
    midi/gs_mod_tremolo_test.cpp
    midi/gs_mod_amplitude_test.cpp
    midi/gs_aftertouch_dest_test.cpp
    midi/gs_mod_tvf_lfo_test.cpp
    midi/gs_key_shift_test.cpp
    midi/gs_part_params_test.cpp
    midi/gs_part_edit_banks_test.cpp
    midi/gs_efx_types_test.cpp
    midi/gs_efx_pedal_test.cpp
    midi/gs_efx_chain_fixture_test.cpp
    midi/gs_system_effects_test.cpp
    midi/gs_cc_rpn_test.cpp
    midi/drum_exclusive_group_test.cpp
    midi/drum_unlisted_key_test.cpp
    midi/gs_efx_send_routing_test.cpp
    midi/gs_efx_convert_test.cpp
    midi/gs_efx_binding_value_test.cpp
    midi/gs_efx_tables_reach_test.cpp
    midi/gs_efx_defaults_test.cpp
    midi/gs_efx_parallel_test.cpp
    midi/gs_efx_realization_test.cpp
    midi/part_fx_runtime_test.cpp
    midi/gs_efx_control_test.cpp
    midi/gs_efx_receiver_range_test.cpp
    midi/gs_efx_controller_settle_test.cpp
    midi/gs_layer_skeleton_test.cpp
    midi/midi_clip_sequencer_test.cpp
    midi/midi_no_alloc_test.cpp
    midi/smf_roundtrip_test.cpp
    midi/smf2_roundtrip_test.cpp
    midi/smf_parser_robustness_test.cpp
    midi/sysex_framing_test.cpp
    midi/clock_sync_domain_test.cpp
    midi/shared_voice_constants_test.cpp
    midi/ump_group_authority_test.cpp
    midi/midi_fx_range_test.cpp
    midi/midi_fx_group_authority_test.cpp
    midi/midi_fx_test.cpp
    midi/midi_fx_nan_config_test.cpp
    midi/sequencer_chase_test.cpp
    midi/sequencer_stop_order_test.cpp
    midi/channel_voice_predicate_test.cpp
    midi/program_map_test.cpp
    midi/gm_gs_resolution_test.cpp
    midi/midi_routing_test.cpp
    mir/grid_snap_bar_length_test.cpp
    mir/tempo_ramp_boundaries_test.cpp
    mir/mir_tempo_grid_test.cpp
    mir/tempo_from_audio_test.cpp
    mir/tempo_octave_evidence_outlier_test.cpp
    mir/mir_warp_test.cpp
    mir/mir_key_chord_onset_test.cpp
    serialize/project_serializer_roundtrip_test.cpp
    serialize/project_part_rig_test.cpp
    serialize/project_serializer_enum_and_budget_test.cpp
    serialize/project_deserialize_fuzz_test.cpp
    serialize/project_default_sr_and_uri_test.cpp
    host/host_seam_test.cpp
    engine/realtime_engine_midi_test.cpp
    engine/instrument_clock_domain_test.cpp
    engine/instrument_automation_test.cpp
    engine/bus_strip_agreement_test.cpp
    engine/midi_clip_gain_test.cpp
    engine/midi_clip_engine_test.cpp
    bindings/binding_project_c_surface_test.cpp
    bindings/binding_project_bounce_test.cpp
    api/sonare_c_project_tempo_test.cpp
    api/sonare_c_project_midi_meter_test.cpp
    api/sonare_c_midi_scaling_test.cpp
    api/sonare_c_scene_warnings_test.cpp
    bindings/project_bounce_overflow_test.cpp
    bindings/project_bounce_tail_channel_test.cpp
    bindings/binding_project_editing_test.cpp
    bindings/binding_project_midi_test.cpp
    bindings/binding_project_part_rig_test.cpp
    bindings/binding_project_soundfont_test.cpp
    bindings/binding_synth_patch_test.cpp
    midi/synth_engine_param_active_test.cpp
    bindings/binding_sample_bank_test.cpp
    arrangement/c_abi_external_stems_test.cpp
  )
  # Tests that need both the arrangement and the mixing subsystems.
  if(BUILD_MIXING)
    target_sources(sonare_tests PRIVATE
      engine/bus_aggregation_test.cpp
      mixing/graph_surround_test.cpp
      engine/mixer_routing_agreement_test.cpp
      api/sonare_c_engine_routing_test.cpp
      api/sonare_c_engine_feedback_test.cpp
    )
  endif()
  if(BUILD_FX)
    target_sources(sonare_tests PRIVATE
      midi/synth/gs_effects_test.cpp
      midi/gs_classic_engine_test.cpp
      midi/gs_classic_nodes_test.cpp
      midi/gs_classic_registry_test.cpp
      midi/gs_classic_types_01a_test.cpp
      midi/gs_classic_types_01b_test.cpp
      midi/gs_classic_types_other_test.cpp
      midi/gs_classic_conformance_test.cpp
    )
  endif()
  target_link_libraries(sonare_tests PRIVATE sonare_arrangement sonare_mir sonare_serialize sonare_midi)
  target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_ARRANGEMENT=1)

  # Composition-assist seam test. Exercises the seam end to end via a mock
  # module + a static layering guard (rt/ + engine/ must not include
  # midi/assist/). The module tests alongside it cover the built-in
  # implementations, and the C ABI test covers the preview/apply pair. Gated by
  # BUILD_ASSIST so a no-assist build compiles cleanly with no assist symbols on
  # the surface.
  if(BUILD_ASSIST)
    target_sources(sonare_tests PRIVATE
      assist/assist_seam_test.cpp
      assist/music_theory_test.cpp
      assist/assist_modules_test.cpp
      api/sonare_c_assist_test.cpp
    )
    target_link_libraries(sonare_tests PRIVATE sonare_assist)
    target_compile_definitions(sonare_tests PRIVATE SONARE_WITH_ASSIST=1)
  endif()
endif()

# Renders scores through the native synth and transcribes them, so it needs
# both the arrangement (synth) and the pitch editor (transcriber).
if(BUILD_ARRANGEMENT AND BUILD_PITCH_EDITOR)
  target_sources(sonare_tests PRIVATE editing/note_transcriber_eval_test.cpp)
endif()

# macOS host backend tests. Built only when a backend is enabled on APPLE; the
# backend static libs are defined in src/host/backends (added before this
# subdirectory). Live-device / system-AU cases inside are tagged "[.]" and stay
# out of the default ctest run.
if(APPLE AND (BUILD_COREAUDIO OR BUILD_COREMIDI OR BUILD_AU_HOST))
  target_sources(sonare_tests PRIVATE host/macos_backends_test.cpp)
  if(BUILD_COREAUDIO)
    target_link_libraries(sonare_tests PRIVATE sonare_host_coreaudio)
    target_compile_definitions(sonare_tests PRIVATE SONARE_HOST_TEST_COREAUDIO=1)
  endif()
  if(BUILD_COREMIDI)
    target_link_libraries(sonare_tests PRIVATE sonare_host_coremidi)
    target_compile_definitions(sonare_tests PRIVATE SONARE_HOST_TEST_COREMIDI=1)
  endif()
  if(BUILD_AU_HOST)
    target_link_libraries(sonare_tests PRIVATE sonare_host_plughost)
    target_compile_definitions(sonare_tests PRIVATE SONARE_HOST_TEST_AU=1)
  endif()
  if(TARGET sonare_host_live_session)
    target_sources(sonare_tests PRIVATE
      host/live_session_test.cpp
      host/live_input_only_test.cpp
      host/live_midi_virtual_source_test.cpp)
    target_link_libraries(sonare_tests PRIVATE sonare_host_live_session)
    if(BUILD_LIVE_DEVICES)
      set_source_files_properties(${PROJECT_SOURCE_DIR}/src/c_api/live_session.cpp PROPERTIES
        COMPILE_DEFINITIONS SONARE_WITH_LIVE_DEVICES=1)
    endif()
  endif()
endif()

# The CLI tests shell out to the built `sonare` binary, which only exists when
# the CLI is built. Register them only then so they do not fail with exit 127
# under -DBUILD_CLI=OFF (e.g. CI's native build matrix).
if(BUILD_CLI AND NOT BUILD_WASM)
  target_sources(sonare_tests
                 PRIVATE cli/cli_contract_test.cpp cli/cli_analysis_test.cpp
                         cli/cli_effects_test.cpp cli/cli_mastering_test.cpp
                         cli/cli_project_test.cpp)
  target_compile_definitions(sonare_tests PRIVATE SONARE_TEST_CLI="$<TARGET_FILE:sonare>")
  add_dependencies(sonare_tests sonare)
endif()

include(CTest)
set(SONARE_TEST_SHARDS 0 CACHE STRING "Register sonare_tests as N Catch2 shards instead of one ctest entry per case (0 = per case)")
set(SONARE_TEST_SHARD_SPEC "" CACHE STRING "Catch2 test spec every shard runs, e.g. [slow] for the hidden slow tier (empty = the default run)")
include(Catch)
if(SONARE_TEST_SHARDS GREATER 0)
  math(EXPR _sonare_last_shard "${SONARE_TEST_SHARDS} - 1")
  set(_sonare_shard_spec)
  if(NOT SONARE_TEST_SHARD_SPEC STREQUAL "")
    set(_sonare_shard_spec "${SONARE_TEST_SHARD_SPEC}")
  endif()
  foreach(_i RANGE ${_sonare_last_shard})
    add_test(NAME sonare_tests-shard-${_i}/${_sonare_last_shard}
      COMMAND sonare_tests ${_sonare_shard_spec} --shard-index ${_i} --shard-count ${SONARE_TEST_SHARDS} --rng-seed 0x5eed --order rand
      WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
  endforeach()
else()
  catch_discover_tests(sonare_tests WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()
