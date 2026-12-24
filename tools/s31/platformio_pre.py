"""Give [env:calc-s31] its own builder, see platformio_builder.py."""

Import("env")

env.Replace(BUILD_SCRIPT="$PROJECT_DIR/tools/s31/platformio_builder.py")
