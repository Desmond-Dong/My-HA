# CMakeLists for M5Stack Tab5 camera external component (platform subdirectory).
# ESPHome detects this and compiles as part of the main library.

# NOTE: The SC202CS IPA tuning (AWB/CCM/LSC/gamma) is NOT compiled here.
# tab5-minimal.yaml enables CONFIG_CAMERA_SC202CS_DEFAULT_IPA_JSON_CONFIGURATION_FILE,
# which makes the official esp_cam_sensor component auto-generate esp_video_ipa_config.c
# from its own sc202cs_default.json (the M5Stack factory calibration). Shipping a
# second sc202cs_ipa_config.c here would create a duplicate esp_ipa_pipeline_get_config
# symbol; the auto-generated official one is the only one that is used.
idf_component_register(
    SRCS "m5_tab5_camera.cpp"
    INCLUDE_DIRS "."
)
