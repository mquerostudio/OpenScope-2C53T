#!/bin/sh
# Regenerate the "Modern" font family (Menu > Display > Font) from DM Sans.
#
# DM Sans is licensed under the SIL Open Font License 1.1; the generated
# bitmap tables are a Modified Version of it and stay under the OFL (see
# firmware/src/fonts/LICENSE-DMSans-OFL.txt and firmware/src/fonts/README.md).
#
# Each size is cut from the SAME cell as the Classic font it replaces at run
# time (height, and baseline = the last ink row of 'H'), so switching
# families moves no layout.
#   Classic small  12 rows, baseline row 8   (SFNS 12 px)
#   Classic medium 16 rows, baseline row 11  (SFNS 16 px)
#   Classic large  24 rows, baseline row 18  (SFNS 24 px)
#   Classic xlarge 39 rows, baseline row 36  (Menlo 48 px, digits charset)
# Digits are tabular (one advance) so readouts do not jitter.
#
# Usage: scripts/generate_fonts_modern.sh [path/to/DMSans-VariableFont_opsz,wght.ttf]
set -e
DM="${1:-$HOME/Library/Fonts/DMSans-VariableFont_opsz,wght.ttf}"
HERE="$(cd "$(dirname "$0")" && pwd)"
GEN="python3 $HERE/generate_font.py"
NOTE="--note=Rendered from DM Sans (SIL OFL 1.1, Copyright 2014 The DM Sans Project Authors); see LICENSE-DMSans-OFL.txt"
$GEN "$DM" 12 font_modern_small  --height 12 --baseline 8  --wght 480 --opsz 9  --threshold 115 --spacing 1 --tabular "$NOTE"
$GEN "$DM" 15 font_modern_medium --height 16 --baseline 11 --wght 450 --opsz 11 --threshold 110 --spacing 1 --tabular "$NOTE"
$GEN "$DM" 24 font_modern_large  --height 24 --baseline 18 --wght 420 --opsz 18 --threshold 110 --spacing 1 --tabular "$NOTE"
$GEN "$DM" 50 font_modern_xlarge --height 39 --baseline 36 --wght 500 --opsz 40 --threshold 110 --spacing 3 --tabular --chars digits "$NOTE"
