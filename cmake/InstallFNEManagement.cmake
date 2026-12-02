# SPDX-License-Identifier: GPL-2.0-only

if (NOT DEFINED DVMFNEMGMT_SOURCE_DIR OR NOT EXISTS "${DVMFNEMGMT_SOURCE_DIR}/pyproject.toml")
    message(FATAL_ERROR "DVMFNEMGMT_SOURCE_DIR must identify the FNE management source directory")
endif ()
if (NOT DEFINED DVMFNEMGMT_INSTALL_DIR OR NOT IS_ABSOLUTE "${DVMFNEMGMT_INSTALL_DIR}")
    message(FATAL_ERROR "DVMFNEMGMT_INSTALL_DIR must be an absolute installation path")
endif ()

# Install application sources and assets without copying local environments,
# caches, or live configuration. Existing destination-only files are retained.
file(INSTALL DIRECTORY "${DVMFNEMGMT_SOURCE_DIR}/"
    DESTINATION "${DVMFNEMGMT_INSTALL_DIR}"
    USE_SOURCE_PERMISSIONS
    FILES_MATCHING
    PATTERN "*.py"
    PATTERN "*.toml"
    PATTERN "*.md"
    PATTERN "*.example.conf"
    PATTERN "*.sh"
    PATTERN "run"
    PATTERN "*.html"
    PATTERN "*.css"
    PATTERN "*.js"
    PATTERN "*.png"
    PATTERN "*.svg"
    PATTERN "*.ico"
    PATTERN "*.jpg"
    PATTERN "*.woff*"
    PATTERN "LICENSE*"
    PATTERN ".venv" EXCLUDE
    PATTERN "venv" EXCLUDE
    PATTERN "__pycache__" EXCLUDE
    PATTERN ".*" EXCLUDE
    PATTERN "build" EXCLUDE
    PATTERN "dist" EXCLUDE
    PATTERN "*.egg-info" EXCLUDE)
