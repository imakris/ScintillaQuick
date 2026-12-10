# Logonomic demo fonts

These two unmodified font files are embedded only by the standalone browser
editor. They match the code and proportional UI families used by Logonomic.
The embeddable ScintillaQuick library does not acquire a font dependency.

Source: [Varinomics/vnm_fonts at 8810e7d1c14ceac8121b09ae62540dc5344885ab](https://github.com/Varinomics/vnm_fonts/tree/8810e7d1c14ceac8121b09ae62540dc5344885ab).

| File | Family | Bytes | SHA-256 |
| --- | --- | ---: | --- |
| UbuntuSansMonoDerivativeVnm-Regular.ttf | Ubuntu Sans Mono derivative vnm | 140,100 | `86f23c1188625152b280df59a63d870b20d4dcd53295c34eac60c070480ce361` |
| RobotoCondensed-Regular.ttf | Roboto Condensed | 462,832 | `a272b33e9606ed59dd12b3d19bbf3abd799680cbf8ac148ce602795326337a03` |

## Ubuntu Sans Mono derivative vnm

Version 1.106; vnm 0.1.5; upstream 1.100. Copyright 2011, 2022, 2023 Canonical Ltd.
Bront modifications by Chris Wendt; vnm derivative 2026. Licensed under the
[Ubuntu Font Licence 1.0](Ubuntu-Font-Licence-1.0.txt).

The shipped bytes are the static Regular output from Varinomics' 0.1.5 builder,
identified by SHA-256 `5725ffcef86d84b2b432757b0f56ada5463e482df8b9d7453282a67c6ee4c7c6`.
Its source inputs are Canonical's Ubuntu Sans Mono at
`c57353c1772eb8aaab9c539e3d42c971a03a5fcd` and Chris Wendt's Bront at
`aef23d9a11416655a8351230edb3c2377061c077`. This demo does not modify the font.

## Roboto Condensed

Version 3.016; 2026. Copyright 2011 The Roboto Project Authors
(https://github.com/googlefonts/roboto-classic). Licensed under the
[SIL Open Font License 1.1](RobotoCondensed-OFL-1.1.txt).

The Regular face comes from `hinted/static/RobotoCondensed-Regular.ttf` in
`Roboto_v3.016.zip`, upstream revision
`5166f3d07889bf7d3732fb72e09623d7e52f862b`. Logonomic's font registry adds a
`(vnm)` family suffix in memory; the original distributed font family is
`Roboto Condensed`. This demo reads its family through `QFontDatabase` and uses
the same embedded bytes for Qt controls and HTML `FontFace` registration.

Neither face includes CJK characters. The demo's **Load font** control can add
a local TTF/OTF with the required coverage; Unicode document preservation does
not depend on glyph availability.
