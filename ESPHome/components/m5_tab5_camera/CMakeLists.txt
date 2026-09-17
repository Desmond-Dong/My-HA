# CMakeLists for M5Stack Tab5 camera external component (platform subdirectory).
# ESPHome detects this and compiles as part of the main library.

# NOTE on the SC202CS IPA tuning (AWB/CCM/LSC/gamma): the __init__.py copies
# sc202cs_default.json (stock Espressif calibration with two documented
# corrections) into the build directory and points
# CONFIG_CAMERA_SC202CS_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE_PATH at it;
# esp_cam_sensor's project_include.cmake hands the path to esp_ipa's
# build-time JSON -> C generator. The two corrections, both anchored to
# official sources:
# - the stock 2292K CCM entry (max coefficient 4.5445) exceeds the +/-4.0
#   ISP hard limit of esp_driver_isp/src/isp_ccm.c and is rescaled to 3.96,
#   so the full calibrated matrix is applied instead of rejected;
# - a CCM gain LUT pins blend strength at 1.0 for all gains, because the ACC
#   strength is otherwise unbounded at high gain (s ~ 7.3 measured) and the
#   overshooting matrix gets rejected, leaving AWB gains only (green cast).
# This component only compiles m5_tab5_camera.cpp.
idf_component_register(
    SRCS "m5_tab5_camera.cpp"
    INCLUDE_DIRS "."
)
