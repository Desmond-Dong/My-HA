import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components.esp32 import add_idf_component, add_idf_sdkconfig_option, VARIANT_ESP32P4, only_on_variant
from esphome.core import CORE
from esphome.core.entity_helpers import setup_entity
from esphome.const import CONF_ID
from esphome.helpers import copy_file_if_changed
from pathlib import Path

CODEOWNERS = ["@Desmond-Dong"]

DEPENDENCIES = ["esp32", "i2c"]
AUTO_LOAD = ["camera"]

CONF_RESOLUTION = "resolution"
CONF_JPEG_QUALITY = "jpeg_quality"
CONF_FRAMERATE = "framerate"
CONF_STREAM_SIZE = "stream_size"


def validate_stream_size(value):
    """Accept "960x540" (or "960X540") and return (width, height)."""
    value = cv.string_strict(value).strip()
    parts = value.lower().split("x")
    if len(parts) != 2:
        raise cv.Invalid(f"stream_size must be WIDTHxHEIGHT, got '{value}'")
    try:
        width, height = int(parts[0]), int(parts[1])
    except ValueError:
        raise cv.Invalid(f"stream_size must be WIDTHxHEIGHT, got '{value}'")
    if not (16 <= width <= 1600 and 16 <= height <= 1200):
        raise cv.Invalid(f"stream_size out of range: {width}x{height} (16..1600 x 16..1200)")
    return width, height

# Custom SC202CS IPA tuning shipped next to this file.
#
# Base: the Tab5-calibrated tuning from esphome PR #16944 (esp_video_camera,
# author tested on this exact board: M5Stack Tab5 + SC202CS/SC2356 module).
# The PR notes that the upstream stock sc202cs_default.json colours are wrong
# and ships a measured replacement; we take its colour pipeline and keep the
# stock spatial/black-level calibration that the PR dropped:
#
# - awb: model 0 (gray world) with a measured gain window
#   (rg 0.573..0.9096, bg 0.5368..0.9634) and 2000 counted pixels, so the
#   loop cannot wander into the wild gains the stock file allowed
#   (rg 0.38..0.879, bg 0.29..0.659) - that wandering is what shows up as
#   green/magenta casts when the scene is not neutral.
# - ccm: the stock table is not a usable CCM at all - unlike every other
#   Espressif sensor tuning file, its rows do not sum to 1
#   (0.41 / 1.27 / 0.15 for the 4583K entry, some rows even sum negative),
#   so it distorts colours instead of correcting them. Replaced with the PR's
#   single measured matrix (rows sum to exactly 1.0):
#       R' =  1.408 R - 0.094 G - 0.314 B
#       G' = -0.130 R + 1.280 G - 0.150 B
#       B' = -0.072 R - 0.173 G + 1.245 B
#   low_luma.threshold is raised to 28 so dark scenes keep the identity
#   matrix (CCM gain on near-black pixels only amplifies noise).
# - saturation 128 -> 136, gamma fixed at 0.518, denoise/sharpen from the PR.
# - lsc (9 CT lens-shading tables) and blc (16 LSB black level) are kept from
#   the stock file: they are spatial/black-level calibration, independent of
#   the broken colour matrix, and dropping them would only lose vignetting and
#   shadow-level correction.
#
# The old CCM gain-LUT workaround is gone: it existed only because the stock
# matrices left the ±4.0 coefficient range enforced by
# esp_driver_isp/src/isp_ccm.c. The measured matrix peaks at 1.408, so it is
# always accepted and the LUT is not needed.
IPA_JSON_NAME = "sc202cs_default.json"

m5_tab5_camera_ns = cg.esphome_ns.namespace("m5_tab5_camera")
# camera::Camera inherits EntityBase + Component (not PollingComponent); the
# component paces itself to the configured framerate inside loop().
M5Tab5Camera = m5_tab5_camera_ns.class_("M5Tab5Camera", cg.Component, cg.EntityBase)
M5Tab5CameraFrameSize = m5_tab5_camera_ns.enum("M5Tab5CameraFrameSize")

FRAME_SIZES = {
    "400X296": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_400X296,
    "640X480": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_640X480,
    "800X600": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_800X600,
    "1024X768": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_1024X768,
    "1280X720": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_1280X720,
    "1280X960": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_1280X960,
    "1600X1200": M5Tab5CameraFrameSize.M5_TAB5_CAMERA_SIZE_1600X1200,
}

CONFIG_SCHEMA = cv.All(
    cv.ENTITY_BASE_SCHEMA.extend(
        {
            cv.GenerateID(): cv.declare_id(M5Tab5Camera),
            cv.Optional(CONF_RESOLUTION, default="800X600"): cv.enum(FRAME_SIZES, upper=True),
            cv.Optional(CONF_STREAM_SIZE): validate_stream_size,
            cv.Optional(CONF_JPEG_QUALITY, default=12): cv.int_range(min=4, max=63),
            cv.Optional(CONF_FRAMERATE, default=10): cv.int_range(min=1, max=30),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    only_on_variant(supported=[VARIANT_ESP32P4]),
)


async def to_code(config):
    cg.add_define("USE_CAMERA")
    var = cg.new_Pvariable(config[CONF_ID])
    await setup_entity(var, config, "camera")
    await cg.register_component(var, config)

    cg.add(var.set_frame_size(config[CONF_RESOLUTION]))
    if CONF_STREAM_SIZE in config:
        width, height = config[CONF_STREAM_SIZE]
        cg.add(var.set_stream_size(width, height))
    cg.add(var.set_jpeg_quality(config[CONF_JPEG_QUALITY]))
    cg.add(var.set_framerate(config[CONF_FRAMERATE]))

    # Version ranges; currently resolves to esp_video 2.6.0 + esp_cam_sensor
    # 2.7.0 + esp_ipa 2.5.0 (full build verified 2026-11, including the custom
    # IPA JSON below). esp_video pulls in esp_cam_sensor transitively.
    add_idf_component(name="espressif/esp_video", ref="^2.4.0")
    add_idf_component(name="espressif/esp_ipa", ref="^2.3.0")

    # Hardware JPEG encoder (ESP32-P4 has a dedicated codec)
    add_idf_sdkconfig_option("CONFIG_JPEG_CONTROLLER_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_JPEG_DECODER_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_JPEG_ENCODER_ENABLED", True)

    # Custom IPA tuning (see IPA_JSON_NAME above): copy the json into the IDF
    # project root and point esp_cam_sensor's Kconfig at it. esp_ipa's
    # CMakeLists resolves the path relative to the project dir and
    # generates the IPA config C source from it at build time.
    copy_file_if_changed(
        Path(__file__).parent / IPA_JSON_NAME,
        CORE.relative_build_path(IPA_JSON_NAME),
    )
    add_idf_sdkconfig_option("CONFIG_CAMERA_SC202CS_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE", True)
    add_idf_sdkconfig_option("CONFIG_CAMERA_SC202CS_DEFAULT_IPA_JSON_CONFIGURATION_FILE", False)
    add_idf_sdkconfig_option(
        "CONFIG_CAMERA_SC202CS_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE_PATH", IPA_JSON_NAME
    )
