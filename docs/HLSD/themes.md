# Themes

Maelstrom has several colour themes. The default is Cherry, a washed-out cherry red. It is picked in
Preferences, next to the dark mode switch, and takes effect after a restart: many widget colors are static
constants that are set before `main()`. For the same reason the choice is in its own `theme.txt` next to the
app config.

`libslic3r/Theme` is the one table. `StateColor`, the SVG loaders, ImGui and the web pages all read the active
theme. `#009688` stays in sources and SVGs as the token that means "accent", and dark grays are written as
Storm has them and go through `Theme::neutral()`. The grays painted into the `*_dark.svg` buttons go through
`Theme::dark_icon_gray()` when the file is loaded.

| id | page | raised | sunken | line | text | quiet | accent | hover |
|---|---|---|---|---|---|---|---|---|
| cherry (default) | #241D1F | #2D2426 | #1B1517 | #554246 | #F3EAEA | #B9A3A6 | #B8505A | #C9646D |
| storm | #16242B | #1B2C34 | #101B21 | #3A515B | #E8F1F0 | #9DB3BA | #D6336C | #E4557F |
| kelp | #1B2520 | #223029 | #141C18 | #405549 | #EAF2EC | #A0B5A7 | #47805A | #5A956D |
| abyss | #1A202C | #212A39 | #131822 | #3E4B62 | #E9EEF6 | #A1AEC4 | #4A76B8 | #5F8ACB |
| ember | #262019 | #302820 | #1C1712 | #594A3B | #F4EDE4 | #BBAA97 | #B0602E | #C4743F |
| orchid | #231E29 | #2D2635 | #1A161F | #514560 | #F0EBF5 | #B0A3BF | #8E5BA6 | #A171B9 |
| graphite | #202124 | #292B2F | #17181A | #494C52 | #EDEEF0 | #A7ABB2 | #6C7480 | #7F8794 |

These are the dark surfaces. Light mode keeps OrcaSlicer's white and gray and takes only the accent.

- White text on an accent has at least 4.5:1 contrast.
- Every dark value inside a theme is unique, because `lightModeColorFor` inverts the map.
- Cherry's accent is red, so errors use a more saturated orange-red and always have an icon and a word.
- `WebView` gives the app's own pages `--mael-accent`, `--mael-accent-hover` and `--mael-dark-page`, `-raised`,
  `-sunken`, `-line`, `-text`, `-quiet`. Websites get nothing.
- `brand/apply_accent_literals.py` converts new hardcoded teal after a merge from upstream.
