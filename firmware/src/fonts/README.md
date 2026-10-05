# Fonts

Two bitmap font families, switchable at run time in **Menu > Display > Font**
(`font_family.c`, persisted in the settings record):

| Family  | Files                    | Source                                   | Licence of the source |
|---------|--------------------------|------------------------------------------|-----------------------|
| Classic | `font_{small,medium,large,xlarge}.c` | SFNS.ttf 12/16/24 px, Menlo.ttc 48 px (2026-03, unchanged) | see project history |
| Modern  | `font_modern_*.c`        | DM Sans 4.004 variable (opsz, wght)      | SIL OFL 1.1           |

## Modern = DM Sans, SIL Open Font License 1.1

`font_modern_*.c` are bitmap renderings of **DM Sans**,
Copyright 2014 The DM Sans Project Authors
(https://github.com/googlefonts/dm-fonts). They are a Modified Version of the
Font Software in the sense of the OFL and are distributed under the SIL Open
Font License 1.1, whose full text is in `LICENSE-DMSans-OFL.txt` next to this
file. The OFL permits bundling with any software, including GPL-3.0 firmware;
the bitmap tables themselves remain under the OFL (they are not relicensed as
GPL), and they may not be sold on their own. The UI calls the family
"Modern"; it is not a font named "DM Sans".

## Regenerating

```
scripts/generate_fonts_modern.sh [path/to/DMSans-VariableFont_opsz,wght.ttf]
```

Every Modern size is cut from the same cell as the Classic size it replaces
(height and baseline row -- the last ink row of 'H': 12/8, 16/11, 24/18,
39/36), so switching family moves no layout. Digits are tabular (one advance per size). The host tests
(`make test-font`) check both families' tables, the cell metrics, the tabular
digits, and every width-checked string in the UI against both families.
