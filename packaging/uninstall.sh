#!/usr/bin/env bash
# Removes FrameFX completely (program, settings, launchers, the layer).
# The same as `install.sh --uninstall`; kept under this name in both apps.
exec bash "$(dirname "${BASH_SOURCE[0]}")/install.sh" --uninstall "$@"
